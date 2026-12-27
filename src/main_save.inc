#define ARC_SESSION_SAV_MAGIC          0x53504341u /* "ACPS" */
#define ARC_SESSION_SAV_VERSION        1u
#define ARC_SESSION_DLG_TRAILER_MAGIC  0x444C4753u /* "DLGS" */
#define ARC_SESSION_EQ9_TRAILER_MAGIC  0x45515339u /* "EQS9" */
#define ARC_SESSION_DRP1_TRAILER_MAGIC 0x44525031u /* "DRP1" */
#define ARC_SESSION_DRP2_TRAILER_MAGIC 0x44525032u /* "DRP2" */
#define ARC_SESSION_DLGX_TRAILER_MAGIC 0x444C4758u /* "DLGX" */
#define ARC_SESSION_CMB2_TRAILER_MAGIC 0x434D4232u /* "CMB2" */
#define ARC_SESSION_CURSE_TRAILER_MAGIC 0x43555253u /* "CURS" */
#define ARC_SESSION_MTEF_TRAILER_MAGIC 0x4D544546u /* "MTEF" */
#define ARC_SESSION_MTMN_TRAILER_MAGIC 0x4D544D4Eu /* "MTMN" */
#define ARC_SESSION_MOBX_TRAILER_MAGIC 0x58424F4Du /* "MOBX" */

typedef struct {
    int32_t tx, ty;
    int32_t orig_tx, orig_ty;
    int8_t max_hp;
    uint32_t art_id, orig_aid, object_flags;
    uint32_t lock_flags;
    uint32_t object_type;
    int32_t dialog_script_id;
    int32_t proto_num;
    uint8_t has_object_id;
    uint8_t object_id_raw[24];
} saved_mobx_t;

static int oid_is_nonnull(const arc_pro_objectid *oid)
{
    if (!oid) return 0;
    if (oid->oid_type != 0) return 1;
    for (size_t i = 8u; i < 24u; ++i) if (oid->raw[i] != 0u) return 1;
    return 0;
}

static size_t game_collect_dur_items(const arc_game_session *gs, arc_sav_wr *w)
{
    size_t n = 0;
    const int32_t holders[] = { gs->inv_pc_h, gs->inv_loot_h, gs->inv_bar_h };
    for (size_t hi = 0; hi < sizeof holders / sizeof holders[0]; ++hi) {
        size_t count = gs->invw ? arc_inv_collection_count(gs->invw, holders[hi]) : 0;
        for (size_t i = 0; i < count && n < 4096u; ++i) {
            int32_t h = arc_inv_collection_at(gs->invw, holders[hi], i);
            int32_t cur = 0, max = 0;
            if (h && arc_inv_durability(gs->invw, h, &cur, &max) && max > 0) {
                if (w) { sav_wr_u32(w, arc_inv_uid(gs->invw, h)); sav_wr_i32(w, cur); sav_wr_i32(w, max); }
                n++;
            }
        }
    }
    for (size_t i = 0; i < ARC_GAME_MAX_GROUND_DROPS && n < 4096u; ++i) {
        if (!gs->ground_drops[i].active || !gs->invw || !gs->ground_drops[i].uid) continue;
        int32_t h = arc_inv_find_uid(gs->invw, gs->ground_drops[i].uid);
        int32_t cur = 0, max = 0;
        if (h && arc_inv_durability(gs->invw, h, &cur, &max) && max > 0) {
            if (w) { sav_wr_u32(w, arc_inv_uid(gs->invw, h)); sav_wr_i32(w, cur); sav_wr_i32(w, max); }
            n++;
        }
    }
    return n;
}

static void game_close_all_modals(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    st->hud.layout.overlay_kind = ARC_UI_OVERLAY_NONE;
    st->hud.story_mode = ARC_HUD_STORY_NONE;
    hm->story_mode = ARC_HUD_STORY_NONE;
    hm->world_map_open = 0;
    hm->options_open = 0;
    hm->schematics_open = 0;
    hm->loot_open = 0;
    hm->sleep_open = 0;
    hm->town_map_open = 0;
    hm->written_open = 0;
    hm->barter_open = 0;
    hm->fate_open = 0;
    hm->follower_menu_open = 0;
    hm->spell_rollout_open = 0;
    hm->skill_rollout_open = 0;
    if (gs->camp.dlg_runner.active) {
        (void)arc_campaign_dlg_close_subui(&gs->camp, ARC_DLGRUN_P1);
        gs->camp.dlg_runner.active = 0;
    }
}

static void game_teleport_and_sync_world(real_map_window_state *st,
                                         int center_tx, int center_ty,
                                         int p1x, int p1y, int p2x, int p2y,
                                         uint32_t p1_rot, uint32_t p2_rot,
                                         int skip_mob_active,
                                         const int8_t *saved_hp,
                                         const uint8_t *saved_looted,
                                         size_t saved_mob_count)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_real_map_scene_set_center(&st->rms_vfs.rms, center_tx, center_ty);
    st->center_tx = center_tx;
    st->center_ty = center_ty;
    st->ctl.center_tx = p1x;
    st->ctl.center_ty = p1y;
    st->ctl.pan_px = 0;
    st->ctl.pan_py = 0;
    st->ctl.press_down = 0;
    st->ctl.dragging = 0;
    st->ctl.has_target = 0;
    st->ctl.has_path = 0;
    st->ctl.p2_has_target = 0;
    st->ctl.p2_has_path = 0;
    gs->p1_buf_dx = 0;
    gs->p1_buf_dy = 0;
    gs->p1_buf_ttl_ms = 0u;
    gs->has_pending_interact = 0;
    gs->pending_interact_is_attack = 0;
    gs->virgil_heal_cd_ms = 0u;
    gs->pc_unconscious = 0u;
    st->hud_model.pc_unconscious = 0;
    st->cam_smooth_valid = 0;
    st->last_render_valid = 0;
    memset(gs->floats, 0, sizeof gs->floats);
    gs->p1_oneshot_anim = 0u;
    gs->p1_oneshot_hold = 0u;
    st->rms_vfs.rms.p1_anim = ARC_ANIM_IDLE;
    st->rms_vfs.rms.p1_frame = 0u;
    if (st->coop || st->ctl.p1_walk) {
        st->rms_vfs.rms.scene.coop.p1x = p1x;
        st->rms_vfs.rms.scene.coop.p1y = p1y;
    }
    if (st->coop || st->game.virgil_joined) {
        st->rms_vfs.rms.scene.coop.p2x = p2x;
        st->rms_vfs.rms.scene.coop.p2y = p2y;
    }
    st->rms_vfs.rms.p1_rot = p1_rot;
    st->rms_vfs.rms.p2_rot = p2_rot;
    {
        arc_walk_win *ww = game_walk_win(st);
        if (ww) arc_walk_win_clear_doors(ww);
    }
    if (st->ctl.walk_migrate) {
        (void)st->ctl.walk_migrate(st->ctl.walk_migrate_ctx, center_tx, center_ty);
    }
    gs->last_p1_tx = p1x;
    gs->last_p1_ty = p1y;
    gs->last_p2_tx = p2x;
    gs->last_p2_ty = p2y;
    gs->last_p2_valid = (st->coop || gs->virgil_joined) ? 1u : 0u;
    game_sec_scripts_dispatch(gs);

    if (st->vfs_borrowed) {
        st->rms_vfs.rms.adapter.skip_mob_active = skip_mob_active ? 1 : 0;
        (void)arc_real_map_vfs_scene_load_mobs(&st->rms_vfs, st->vfs_borrowed, "maps\\arcanum1-024-fixed");
        memset(gs->mob_anim, 0, sizeof gs->mob_anim);
        memset(gs->vfx, 0, sizeof gs->vfx);
        for (size_t i = 0; i < ARC_GAME_MAX_MOBS; i++) {
            gs->mob_hp[i] = GAME_CB_MOB_HP_DEFAULT; /* ARC-03: named default, per-.pro below */
            gs->mob_max_hp[i] = 0;
            gs->mob_looted[i] = 0;
            gs->mob_unlocked[i] = 0;
            gs->mob_pickpocketed[i] = 0;
            gs->mob_trap_spotted[i] = 0;
            gs->mob_trap_disarmed[i] = 0;
        }
        /* ARC-03: the restored map state is authoritative — engaged-mob
         * actors from the pre-load session are dropped. */
        game_combat_clear_mobs(gs);
        (void)arc_campaign_ai_reset(&gs->camp);
        for (size_t mi = 0; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
            gs->mob_orig_aid[mi] = st->rms_vfs.mob_meta[mi].art_id;
            gs->mob_orig_tx[mi]  = st->rms_vfs.mob_meta[mi].tx;
            gs->mob_orig_ty[mi]  = st->rms_vfs.mob_meta[mi].ty;
            gs->mob_ai_id[mi] = arc_campaign_mob_ai_id((uint32_t)mi); /* ARC-32 */
            if (saved_hp && mi < saved_mob_count) {
                gs->mob_hp[mi] = saved_hp[mi];
                gs->mob_looted[mi] = saved_looted ? saved_looted[mi] : 0;
            } else if (is_mob_initial_corpse(&st->rms_vfs.mob_meta[mi])) {
                gs->mob_hp[mi] = 0;
            }
            if (gs->mob_hp[mi] <= 0) {
                set_mob_corpse_art(&st->rms_vfs, mi);
            }
        }
        if (skip_mob_active) {
            sync_crash_passenger_corpses(gs, &st->rms_vfs);
        }
    }
}

/* ARC-11: sector-container loot state keyed by full tile coordinates (the
 * old 8-bit (tx*31+ty*17) hash collided for sectors 256 tiles apart and let
 * unrelated destinations share loot flags). Bounded FIFO of remembered
 * looted sectors; unlisted == never looted — except that flags loaded from
 * a LEGACY save (hash mirror, no coordinates recoverable) keep matching
 * their old hash so old saves never un-loot containers (pre-commit gate). */
static int game_sec_looted(const arc_game_session *gs, int32_t tx, int32_t ty)
{
    if (!gs) return 0;
    for (int32_t i = 0; i < gs->sec_looted_count; i++) {
        if (gs->sec_looted_tx[i] == tx && gs->sec_looted_ty[i] == ty) return 1;
    }
    return gs->sec_looted_legacy[
        (((uint32_t)tx * 31u + (uint32_t)ty * 17u) & 0xFFu)] != 0;
}

static void game_sec_loot_mark(arc_game_session *gs, int32_t tx, int32_t ty)
{
    if (!gs || game_sec_looted(gs, tx, ty)) return;
    int32_t slot = gs->sec_looted_count;
    if (slot >= ARC_GAME_SEC_LOOT_MAX) {          /* FIFO: forget oldest */
        slot = ARC_GAME_SEC_LOOT_MAX - 1;
        memmove(gs->sec_looted_tx, gs->sec_looted_tx + 1,
                sizeof gs->sec_looted_tx - sizeof gs->sec_looted_tx[0]);
        memmove(gs->sec_looted_ty, gs->sec_looted_ty + 1,
                sizeof gs->sec_looted_ty - sizeof gs->sec_looted_ty[0]);
    } else {
        gs->sec_looted_count++;
    }
    gs->sec_looted_tx[slot] = tx;
    gs->sec_looted_ty[slot] = ty;
}

static int game_save_slot(real_map_window_state *st, int slot_idx)
{
    if (!st || slot_idx < 0 || slot_idx >= 5) return -1;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    if (hm->hp <= 0 && hm->max_hp > 0) {
        hm->status_line = "Cannot save while dead.";
        return -1;
    }
    char slot_name[32];
    slot_name_for_idx(slot_idx, slot_name, sizeof slot_name);

    size_t ext_n = (gs->dlg_lflag_ext_count > 0 && gs->dlg_lflag_ext_ids &&
                    gs->dlg_lflag_ext_flags && gs->dlg_lflag_ext_vars)
                       ? (size_t)gs->dlg_lflag_ext_count : 0u;
    if (ext_n > ARC_GAME_DLG_LFLAG_EXT_MAX) ext_n = ARC_GAME_DLG_LFLAG_EXT_MAX;
    size_t mobx_n = st->rms_vfs.mob_count < ARC_GAME_MAX_MOBS
                        ? st->rms_vfs.mob_count : ARC_GAME_MAX_MOBS;
    game_weapon_save_hp(gs);
    size_t wep_n = game_collect_dur_items(gs, NULL);
    size_t drop_extra = 0u;
    for (size_t i = 0; i < ARC_GAME_MAX_GROUND_DROPS; i++) {
        if (!gs->ground_drops[i].active) continue;
        drop_extra += 116u;
        if (gs->invw && gs->ground_drops[i].uid != 0) {
            int32_t dh = arc_inv_find_uid(gs->invw, gs->ground_drops[i].uid);
            if (dh != 0) {
                size_t rlen = 0u;
                (void)arc_inv_raw(gs->invw, dh, &rlen);
                if (rlen > 65536u) return -1;
                drop_extra += rlen;
            }
        }
    }
    size_t buf_cap = 131072u + ext_n * 84u + drop_extra + 64u + ARC_GAME_MAX_MOBS +
                     8u + ARC_MT_MAX_CRITTERS * ARC_MT_MAX_EFFECTS * 20u +
                     8u + (size_t)ARC_MT_MAX_CRITTERS * (size_t)ARC_MT_MAX_MAINTAINED * 72u +
                     8u + mobx_n * 70u + 4u + wep_n * 12u;
    uint8_t *buf = (uint8_t *)calloc(1, buf_cap);
    if (!buf) return -1;

    int p1x = game_p1x(st);
    int p1y = game_p1y(st);
    int p2x = (st->coop || gs->virgil_joined) ? st->rms_vfs.rms.scene.coop.p2x : (p1x - 1);
    int p2y = (st->coop || gs->virgil_joined) ? st->rms_vfs.rms.scene.coop.p2y : (p1y - 1);

    arc_sav_wr w = { buf, buf_cap, 0, 0 };
    sav_wr_u32(&w, ARC_SESSION_SAV_MAGIC);
    sav_wr_u32(&w, ARC_SESSION_SAV_VERSION);
    sav_wr_i32(&w, gs->char_idx);
    sav_wr_i32(&w, gs->custom_mode);
    sav_wr_i32(&w, gs->custom_race);
    sav_wr_i32(&w, gs->custom_bg);
    sav_wr_str(&w, gs->custom_name, 64);
    sav_wr_i32(&w, gs->virgil_met);
    sav_wr_i32(&w, gs->dlg_reaction);
    sav_wr_i32(&w, hm->follower_cmd_state);

    sav_wr_i32(&w, p1x);
    sav_wr_i32(&w, p1y);
    sav_wr_i32(&w, p2x);
    sav_wr_i32(&w, p2y);
    sav_wr_i32(&w, st->rms_vfs.rms.center_tx);
    sav_wr_i32(&w, st->rms_vfs.rms.center_ty);
    sav_wr_u32(&w, st->rms_vfs.rms.p1_rot);
    sav_wr_u32(&w, st->rms_vfs.rms.p2_rot);
    sav_wr_i32(&w, st->rms_vfs.rms.adapter.skip_mob_active);

    sav_wr_i32(&w, hm->hp);
    sav_wr_i32(&w, hm->max_hp);
    sav_wr_i32(&w, hm->fatigue);
    sav_wr_i32(&w, hm->max_fatigue);
    sav_wr_i32(&w, hm->ap);
    sav_wr_i32(&w, hm->max_ap);
    sav_wr_i32(&w, hm->aptitude);
    sav_wr_i32(&w, hm->pc_aptitude);
    sav_wr_i32(&w, hm->day);
    sav_wr_i32(&w, hm->hour);
    sav_wr_i32(&w, hm->minute);
    sav_wr_i32(&w, hm->combat_tb);
    sav_wr_i32(&w, (int32_t)st->hud.layout.cfg.compact_ui);
    sav_wr_i32(&w, hm->p2_hp);
    sav_wr_i32(&w, hm->p2_max_hp);
    sav_wr_i32(&w, hm->pc_level);
    sav_wr_i32(&w, hm->pc_xp);
    sav_wr_i32(&w, hm->pc_gold);
    sav_wr_i32(&w, hm->pc_char_points);
    sav_wr_i32(&w, hm->fate_points);
    sav_wr_i32(&w, hm->barter_merchant_gold);
    for (int i = 0; i < 8; i++) sav_wr_i32(&w, hm->pc_stats[i]);
    for (int i = 0; i < 16; i++) sav_wr_i32(&w, hm->pc_skill_ranks[i]);
    for (int i = 0; i < 8; i++) sav_wr_i32(&w, hm->pc_tech_ranks[i]);
    for (int i = 0; i < 16; i++) sav_wr_i32(&w, hm->pc_spell_ranks[i]);

    sav_wr_str(&w, hm->pc_name, 64);
    sav_wr_str(&w, hm->pc_race_bg, 96);
    sav_wr_str(&w, hm->location_name, 64);
    sav_wr_str(&w, hm->eq_weapon, 64);
    sav_wr_str(&w, hm->eq_armor, 64);
    sav_wr_str(&w, hm->eq_boots, 64);
    sav_wr_str(&w, hm->eq_ring, 64);

    uint32_t inv_n = hm->inv_count <= 12 ? (uint32_t)hm->inv_count : 12u;
    sav_wr_u32(&w, inv_n);
    for (uint32_t i = 0; i < 12u; i++) {
        sav_wr_str(&w, (i < inv_n) ? hm->inv_items[i] : NULL, 64);
    }
    for (int i = 0; i < 8; i++) sav_wr_i32(&w, gs->shop_bought[i]);
    for (int i = 0; i < 128; i++) sav_wr_u32(&w, gs->dlg_gflags[i]);
    sav_wr_i32(&w, gs->dlg_lflag_count);
    for (int i = 0; i < 64; i++) sav_wr_i32(&w, gs->dlg_lflag_ids[i]);
    for (int i = 0; i < 64; i++) {
        for (int j = 0; j < 4; j++) sav_wr_u32(&w, gs->dlg_lflags[i][j]);
    }
    /* ARC-11: legacy 256-byte hash mirror at the exact old stream position —
     * old builds keep their behavior; new builds restore the authoritative
     * full-coordinate trailing manifest below. Flags inherited from a LOADED
     * legacy save (sec_looted_legacy) ride along so their containers stay
     * looted across this re-save (pre-commit gate: no round-trip loss). */
    uint8_t sec_mirror[256];
    memcpy(sec_mirror, gs->sec_looted_legacy, sizeof sec_mirror);
    for (int32_t i = 0; i < gs->sec_looted_count; i++) {
        sec_mirror[(((uint32_t)gs->sec_looted_tx[i] * 31u +
                     (uint32_t)gs->sec_looted_ty[i] * 17u) & 0xFFu)] |= 1;
    }
    sav_wr_bytes(&w, sec_mirror, sizeof sec_mirror);

    uint32_t mc = (uint32_t)st->rms_vfs.mob_count;
    if (mc > ARC_GAME_MAX_MOBS) mc = ARC_GAME_MAX_MOBS;
    sav_wr_u32(&w, mc);
    for (uint32_t i = 0; i < mc; i++) {
        sav_wr_u8(&w, (uint8_t)gs->mob_hp[i]);
        sav_wr_u8(&w, gs->mob_looted[i]);
    }

    sav_wr_u64(&w, gs->camp.sim_time_ms);
    sav_wr_i32(&w, gs->camp.vmstate.story_state);
    for (int i = 0; i < ARC_VMSTATE_GLOBAL_VARS; i++) {
        sav_wr_i32(&w, gs->camp.vmstate.global_vars[i]);
    }
    for (int i = 0; i < ARC_VMSTATE_GLOBAL_FLAG_WORDS; i++) {
        sav_wr_u32(&w, gs->camp.vmstate.global_flags[i]);
    }
    sav_wr_u32(&w, (uint32_t)gs->camp.vmstate.active_pc);
    for (int p = 0; p < ARC_VMSTATE_MAX_PCS; p++) {
        sav_wr_i32(&w, gs->camp.vmstate.pc_handle[p]);
        for (int i = 0; i < ARC_VMSTATE_PC_VARS; i++) {
            sav_wr_i32(&w, gs->camp.vmstate.pc_vars[p][i]);
        }
        for (int i = 0; i < ARC_VMSTATE_PC_FLAG_WORDS; i++) {
            sav_wr_u32(&w, gs->camp.vmstate.pc_flags[p][i]);
        }
    }

    sav_wr_u32(&w, gs->camp.quests.global_count);
    for (uint32_t i = 0; i < gs->camp.quests.global_count; i++) {
        sav_wr_i32(&w, gs->camp.quests.global_quests[i].id);
        sav_wr_i32(&w, gs->camp.quests.global_quests[i].state);
        sav_wr_u8(&w, gs->camp.quests.global_quests[i].botched);
        sav_wr_u8(&w, gs->camp.quests.global_quests[i].dirty);
    }
    for (int p = 0; p < ARC_QUEST_MAX_PCS; p++) {
        sav_wr_u32(&w, gs->camp.quests.pc_count[p]);
        for (uint32_t i = 0; i < gs->camp.quests.pc_count[p]; i++) {
            sav_wr_i32(&w, gs->camp.quests.pc_quests[p][i].id);
            sav_wr_i32(&w, gs->camp.quests.pc_quests[p][i].state);
            sav_wr_u8(&w, gs->camp.quests.pc_quests[p][i].botched);
            sav_wr_u8(&w, gs->camp.quests.pc_quests[p][i].dirty);
        }
    }
    sav_wr_u32(&w, gs->camp.quests.rumor_count);
    for (uint32_t i = 0; i < gs->camp.quests.rumor_count; i++) {
        sav_wr_i32(&w, gs->camp.quests.rumors[i].id);
        sav_wr_u8(&w, gs->camp.quests.rumors[i].state);
    }
    sav_wr_i32(&w, gs->camp.quests.story_state);

    /* ARC-10: learned schematic bitmap (optional trailing field — readers
     * treat a short buffer as "not present" and keep their defaults). */
    {
        uint8_t kbuf[ARC_MT_KNOWN_SCHEMATICS_BYTES];
        size_t klen = 0;
        if (arc_mt_pack_known_schematics(&gs->camp.mt_state, kbuf,
                                         sizeof kbuf, &klen) == ARC_MT_OK) {
            sav_wr_bytes(&w, kbuf, klen);
        }
    }

    /* ARC-10 (review r3 P1): persist the pack's per-slot .pro foundations
     * and quantities so crafting components (and every other instance-
     * backed pack item) survive save/load as REAL instances instead of
     * name-only view ghosts. Slots without a resolvable instance are
     * written as pro 0 and keep the legacy name-only behavior on load. */
    {
        uint32_t mn = (uint32_t)hm->inv_count;
        if (mn > GAME_INV_CAP) mn = GAME_INV_CAP;
        sav_wr_u32(&w, mn);
        for (uint32_t i = 0; i < mn; i++) {
            int32_t pro = 0, qty = 0;
            if (gs->invw && gs->inv_pc_h && gs->inv_uids[i] != 0) {
                int32_t h = arc_inv_find_uid(gs->invw, gs->inv_uids[i]);
                if (h != 0) {
                    pro = arc_inv_pro_id(gs->invw, h);
                    int32_t q = arc_inv_quantity(gs->invw, h);
                    qty = (q > 0) ? q : 1;
                }
            }
            sav_wr_i32(&w, pro);
            sav_wr_i32(&w, qty);
        }
    }

    /* ARC-11: optional trailing full-coordinate sector-loot manifest (the
     * authoritative state; the 256-byte legacy mirror above only serves old
     * builds). Absent in legacy saves -> the loader keeps the empty store. */
    sav_wr_u32(&w, (uint32_t)gs->sec_looted_count);
    for (int32_t i = 0; i < gs->sec_looted_count; i++) {
        sav_wr_i32(&w, gs->sec_looted_tx[i]);
        sav_wr_i32(&w, gs->sec_looted_ty[i]);
    }

    /* ARC-11: optional trailing travel-mob manifest — every record kind
     * (dead, looted, wounded — a wound survives a save/load round trip
     * exactly like it survives a travel), most recent first, bounded. */
    int32_t tm_idx[ARC_TRAVEL_MOB_SAVE_MAX];
    uint32_t tm_n = 0;
    for (int32_t i = s_travel_mobs.count - 1;
         i >= 0 && tm_n < ARC_TRAVEL_MOB_SAVE_MAX; i--) {
        tm_idx[tm_n++] = i;
    }
    sav_wr_u32(&w, tm_n);
    for (uint32_t i = 0; i < tm_n; i++) {
        const arc_travel_mob_rec *rec = &s_travel_mobs.recs[tm_idx[i]];
        sav_wr_u32(&w, (uint32_t)rec->aid);
        sav_wr_i32(&w, rec->tx);
        sav_wr_i32(&w, rec->ty);
        sav_wr_u8(&w, (uint8_t)rec->hp);
        sav_wr_u8(&w, rec->looted);
    }

    /* ARC-11: the legacy loot flags ride along VERBATIM — no inference from
     * the hash mirror (a bit sharing a slot with a saved coordinate belongs
     * to BOTH and must survive the round trip exactly). */
    sav_wr_bytes(&w, gs->sec_looted_legacy, sizeof gs->sec_looted_legacy);

    /* ARC-20 (pre-commit gate): trailing equipped-weapon MANIFEST SLOT —
     * the pack view slot holding the wielded instance (0xFFFFFFFF = none).
     * The load validates it strictly (slot bound, restored uid, resolvable
     * WEAPON-kind .pro) before rebinding; legacy saves without the field
     * fail closed to cleared equipment. */
    {
        uint32_t eq_slot = 0xFFFFFFFFu;
        if (gs->eq_weapon_uid != 0) {
            size_t inv_lim = hm->inv_count < GAME_INV_CAP ? hm->inv_count : GAME_INV_CAP;
            for (size_t i = 0; i < inv_lim; i++) {
                if (gs->inv_uids[i] == gs->eq_weapon_uid) {
                    eq_slot = (uint32_t)i;
                    break;
                }
            }
        }
        sav_wr_u32(&w, eq_slot);
    }

    /* ARC-21: trailing fate-pending bitmask (fate_ui choice order — spent
     * points whose effect has not triggered yet). Legacy saves without
     * the field load as "nothing pending" (the reader clears first). */
    sav_wr_u32(&w, (uint32_t)(hm->fate_pending & 0xFFFu));

    /* Extended dialogue variables, reputations, blessings, met NPCs & map mask */
    sav_wr_u32(&w, ARC_SESSION_DLG_TRAILER_MAGIC);
    sav_wr_i32(&w, (int32_t)gs->pc_alignment);
    sav_wr_u32(&w, gs->world_map_discovered_mask);
    sav_wr_u64(&w, gs->reputations_mask);
    sav_wr_u64(&w, gs->blessings_mask);
    sav_wr_i32(&w, (int32_t)gs->dlg_met_count);
    for (int i = 0; i < 64; i++) sav_wr_i32(&w, gs->dlg_met_ids[i]);
    for (int i = 0; i < 256; i++) sav_wr_i32(&w, gs->dlg_gvars[i]);
    sav_wr_i32(&w, (int32_t)gs->dlg_lflag_count);
    for (int i = 0; i < 64; i++) sav_wr_i32(&w, gs->dlg_lflag_ids[i]);
    for (int i = 0; i < 64; i++) {
        for (int j = 0; j < 16; j++) sav_wr_i32(&w, gs->dlg_lvars[i][j]);
    }

    game_equipment_slot slots[9];
    game_equipment_slots(gs, hm, slots);
    uint32_t save_slots[9];
    uint8_t used_slot[GAME_INV_CAP] = { 0 };
    size_t inv_lim = hm->inv_count < GAME_INV_CAP ? hm->inv_count : GAME_INV_CAP;
    for (int e = 0; e < 9; e++) save_slots[e] = 0xFFFFFFFFu;
    for (int e = 0; e < 9; e++) {
        uint32_t uid = *slots[e].uid;
        if (uid == 0) continue;
        for (size_t i = 0; i < inv_lim; i++) {
            if (!used_slot[i] && gs->inv_uids[i] == uid) {
                save_slots[e] = (uint32_t)i;
                used_slot[i] = 1;
                break;
            }
        }
    }
    /* ARC-20: main-hand weapon (e == 0) only binds via live pack UID, never name-only fallback. */
    static const uint8_t eq_slot_cov[9] = { 0, 0, 4, 5, 5, 2, 3, 1, 6 };
    for (int e = 1; e < 9; e++) {
        if (*slots[e].uid != 0 || *slots[e].name == NULL) continue;
        for (size_t i = 0; i < inv_lim; i++) {
            if (!used_slot[i] && hm->inv_items[i] == *slots[e].name) {
                save_slots[e] = (uint32_t)i;
                used_slot[i] = 1;
                break;
            }
        }
    }
    for (int e = 1; e < 9; e++) {
        if (*slots[e].uid != 0 || *slots[e].name == NULL || save_slots[e] != 0xFFFFFFFFu) continue;
        for (size_t i = 0; i < inv_lim; i++) {
            if (!used_slot[i] && gs->inv_uids[i] == 0 && hm->inv_items[i] &&
                strcmp(hm->inv_items[i], *slots[e].name) == 0) {
                save_slots[e] = (uint32_t)i;
                used_slot[i] = 1;
                break;
            }
        }
    }
    for (int e = 1; e < 9; e++) {
        if (*slots[e].uid != 0 || *slots[e].name == NULL || save_slots[e] != 0xFFFFFFFFu) continue;
        for (size_t i = 0; i < inv_lim; i++) {
            if (used_slot[i] || gs->inv_uids[i] == 0 || !hm->inv_items[i] ||
                strcmp(hm->inv_items[i], *slots[e].name) != 0) continue;

            arc_map_gameplay_fields gf = { 0 };
            int32_t h = gs->invw ? arc_inv_find_uid(gs->invw, gs->inv_uids[i]) : 0;
            int pro_ok = (h != 0 &&
                game_resolve_gameplay_fields(gs,
                    arc_inv_pro_id(gs->invw, h), &gf) == ARC_FMT_OK);
            if (pro_ok) {
                uint32_t cov = (gf.item_inv_aid >> 14) & 7u;
                if (gf.object_type != ARC_OBJ_TYPE_ARMOR ||
                    (e == 1 ? (cov >= 1u && cov <= 6u) : cov != eq_slot_cov[e])) continue;
            }

            save_slots[e] = (uint32_t)i;
            used_slot[i] = 1;
            break;
        }
    }
    sav_wr_u32(&w, ARC_SESSION_EQ9_TRAILER_MAGIC);
    for (int e = 0; e < 9; e++) {
        sav_wr_u32(&w, save_slots[e]);
        sav_wr_str(&w, save_slots[e] != 0xFFFFFFFFu ? *slots[e].name : NULL, 64);
    }

    uint32_t drop_n = 0;
    for (size_t i = 0; i < ARC_GAME_MAX_GROUND_DROPS; i++) {
        if (gs->ground_drops[i].active) drop_n++;
    }
    sav_wr_u32(&w, ARC_SESSION_DRP2_TRAILER_MAGIC);
    sav_wr_u32(&w, drop_n);
    for (size_t i = 0; i < ARC_GAME_MAX_GROUND_DROPS; i++) {
        if (!gs->ground_drops[i].active) continue;
        int32_t dh = (gs->invw && gs->ground_drops[i].uid != 0)
                         ? arc_inv_find_uid(gs->invw, gs->ground_drops[i].uid) : 0;
        uint32_t has_inst = (dh != 0) ? 1u : 0u;
        int32_t pro_id = (dh != 0) ? arc_inv_pro_id(gs->invw, dh) : gs->ground_drops[i].pro_id;
        int32_t qty = (dh != 0) ? arc_inv_quantity(gs->invw, dh) : gs->ground_drops[i].qty;
        if (qty < 1) qty = 1;
        sav_wr_i32(&w, pro_id);
        sav_wr_i32(&w, qty);
        sav_wr_i32(&w, gs->ground_drops[i].map_id > 0 ? gs->ground_drops[i].map_id : 5000);
        sav_wr_i32(&w, gs->ground_drops[i].tx);
        sav_wr_i32(&w, gs->ground_drops[i].ty);
        sav_wr_u32(&w, has_inst);
        sav_wr_str(&w, gs->ground_drops[i].name, 64);
        if (has_inst) {
            size_t rlen = 0u;
            const uint8_t *raw = arc_inv_raw(gs->invw, dh, &rlen);
            if (rlen > 65536u) {
                w.err = 1;
                break;
            }
            sav_wr_u32(&w, arc_inv_object_type(gs->invw, dh));
            sav_wr_u32(&w, arc_inv_flags(gs->invw, dh));
            sav_wr_i32(&w, arc_inv_weight(gs->invw, dh));
            sav_wr_i32(&w, arc_inv_base_worth(gs->invw, dh));
            sav_wr_i32(&w, arc_inv_magic_worth(gs->invw, dh));
            sav_wr_i32(&w, arc_inv_charges(gs->invw, dh));
            sav_wr_u32(&w, (uint32_t)rlen);
            if (raw && rlen > 0u) sav_wr_bytes(&w, raw, rlen);
        }
    }

    sav_wr_u32(&w, ARC_SESSION_DLGX_TRAILER_MAGIC);
    sav_wr_u32(&w, (uint32_t)ext_n);
    for (size_t i = 0; i < ext_n; i++) {
        sav_wr_i32(&w, gs->dlg_lflag_ext_ids[i]);
        for (int j = 0; j < 4; j++) sav_wr_u32(&w, gs->dlg_lflag_ext_flags[i][j]);
        for (int j = 0; j < 16; j++) sav_wr_i32(&w, gs->dlg_lflag_ext_vars[i][j]);
    }

    sav_wr_u32(&w, ARC_SESSION_CMB2_TRAILER_MAGIC);
    sav_wr_u32(&w, gs->eq_weapon_hp_uid);
    sav_wr_i32(&w, gs->eq_weapon_hp);
    sav_wr_i32(&w, gs->eq_weapon_max_hp);
    {
        uint32_t cflags = (uint32_t)(gs->p1_called_shot & 3u) |
                          ((uint32_t)(gs->p1_prowling & 1u) << 8) |
                          ((uint32_t)(gs->virgil_joined ? 1u : 0u) << 9) |
                          ((uint32_t)(gs->p1_always_run & 1u) << 10) |
                          ((uint32_t)(gs->pc_unconscious & 1u) << 11) |
                          ((uint32_t)(gs->opt_difficulty & 3u) << 16) |
                          ((uint32_t)(gs->pc_poison_ticks & 0xFu) << 18) |
                          ((uint32_t)(gs->pc_bonus_hp_cp & 0x1Fu) << 22) |
                          ((uint32_t)(gs->pc_bonus_ft_cp & 0x1Fu) << 27);
        sav_wr_u32(&w, cflags);
    }
    {
        uint32_t cmb_mc = (uint32_t)st->rms_vfs.mob_count;
        if (cmb_mc > ARC_GAME_MAX_MOBS) cmb_mc = ARC_GAME_MAX_MOBS;
        sav_wr_u32(&w, cmb_mc);
        for (uint32_t i = 0; i < cmb_mc; i++) {
            uint8_t mf = (uint8_t)((gs->mob_unlocked[i] & 1u) |
                                   ((gs->mob_pickpocketed[i] & 1u) << 1) |
                                   ((gs->mob_trap_spotted[i] & 1u) << 2) |
                                   ((gs->mob_trap_disarmed[i] & 1u) << 3) |
                                   ((st->rms_vfs.mob_meta[i].lock_flags & 1u) << 4) | 0x20u);
            uint8_t open_bit = 0u;
            if (st->rms_vfs.mob_meta[i].object_type == ARC_OBJ_TYPE_PORTAL)
                open_bit = (st->rms_vfs.mob_meta[i].object_flags & ARC_OBJ_FLAG_NO_BLOCK) ? 0x40u : 0u;
            else if (st->rms_vfs.mob_meta[i].object_type == ARC_OBJ_TYPE_CONTAINER)
                open_bit = (st->rms_vfs.mob_meta[i].lock_flags & 2u) ? 0x40u : 0u;
            mf |= open_bit | 0x80u;
            sav_wr_u8(&w, mf);
        }
    }

    sav_wr_u32(&w, ARC_SESSION_CURSE_TRAILER_MAGIC);
    sav_wr_u64(&w, gs->curses_mask);
    {
        uint32_t crit_count = 0u, eff_count = 0u, maint_count = 0u;
        for (int ci = 0; ci < ARC_MT_MAX_CRITTERS; ci++) {
            const arc_mt_critter *critter = &gs->camp.mt_state.critters[ci];
            if (!critter->alive) continue;
            crit_count++;
            for (int ei = 0; ei < ARC_MT_MAX_EFFECTS; ei++) {
                if (critter->effects[ei].active) eff_count++;
            }
            for (int mi = 0; mi < ARC_MT_MAX_MAINTAINED; mi++) {
                if (critter->maintained[mi].active) maint_count++;
            }
        }
        sav_wr_u32(&w, ARC_SESSION_MTEF_TRAILER_MAGIC);
        sav_wr_u32(&w, crit_count);
        for (int ci = 0; ci < ARC_MT_MAX_CRITTERS; ci++) {
            const arc_mt_critter *critter = &gs->camp.mt_state.critters[ci];
            if (!critter->alive) continue;
            sav_wr_u32(&w, critter->critter_id);
            sav_wr_i32(&w, critter->fatigue);
            sav_wr_i32(&w, critter->aptitude);
            sav_wr_i32(&w, critter->resist_threshold);
        }
        sav_wr_u32(&w, eff_count);
        for (int ci = 0; ci < ARC_MT_MAX_CRITTERS; ci++) {
            const arc_mt_critter *critter = &gs->camp.mt_state.critters[ci];
            if (!critter->alive) continue;
            for (int ei = 0; ei < ARC_MT_MAX_EFFECTS; ei++) {
                const arc_mt_effect *eff = &critter->effects[ei];
                if (!eff->active) continue;
                sav_wr_u32(&w, critter->critter_id);
                sav_wr_i32(&w, eff->effect_id);
                sav_wr_i32(&w, eff->spell_index);
                sav_wr_u32(&w, eff->caster_id);
                sav_wr_i32(&w, eff->duration_kind);
            }
        }
        sav_wr_u32(&w, ARC_SESSION_MTMN_TRAILER_MAGIC);
        sav_wr_u32(&w, maint_count);
        for (int ci = 0; ci < ARC_MT_MAX_CRITTERS; ci++) {
            const arc_mt_critter *critter = &gs->camp.mt_state.critters[ci];
            if (!critter->alive) continue;
            for (int mi = 0; mi < ARC_MT_MAX_MAINTAINED; mi++) {
                const arc_mt_maintained *m = &critter->maintained[mi];
                if (!m->active) continue;
                sav_wr_u32(&w, critter->critter_id);
                sav_wr_i32(&w, m->spell_index);
                sav_wr_u32(&w, m->target_id);
                sav_wr_i32(&w, m->maintain_cost);
                sav_wr_i32(&w, m->effect_id);
                sav_wr_i32(&w, m->fx_kind);
                sav_wr_i32(&w, m->magnitude);
                sav_wr_i32(&w, m->dmg_type);
                sav_wr_i32(&w, m->no_resist);
                sav_wr_u32(&w, m->link_n <= 8u ? m->link_n : 8u);
                for (uint32_t li = 0; li < 8u; li++) sav_wr_u32(&w, m->link_ids[li]);
            }
        }
        sav_wr_u32(&w, ARC_SESSION_MOBX_TRAILER_MAGIC);
        sav_wr_u32(&w, (uint32_t)mobx_n);
        for (size_t i = 0; i < mobx_n; i++) {
            sav_wr_i32(&w, st->rms_vfs.mob_meta[i].tx);
            sav_wr_i32(&w, st->rms_vfs.mob_meta[i].ty);
            sav_wr_u32(&w, st->rms_vfs.mob_meta[i].art_id);
            sav_wr_u32(&w, gs->mob_orig_aid[i]);
            sav_wr_u32(&w, st->rms_vfs.mob_meta[i].object_flags);
            sav_wr_u32(&w, st->rms_vfs.mob_meta[i].lock_flags);
            sav_wr_u32(&w, st->rms_vfs.mob_meta[i].object_type);
            sav_wr_i32(&w, st->rms_vfs.mob_meta[i].dialog_script_id);
            sav_wr_i32(&w, st->rms_vfs.mob_meta[i].proto_num);
            sav_wr_u8(&w, (uint8_t)(st->rms_vfs.mob_meta[i].has_object_id &&
                                     oid_is_nonnull(&st->rms_vfs.mob_meta[i].object_id)));
            for (size_t j = 0; j < 24u; ++j)
                sav_wr_u8(&w, st->rms_vfs.mob_meta[i].object_id.raw[j]);
            sav_wr_i32(&w, gs->mob_orig_tx[i]);
            sav_wr_i32(&w, gs->mob_orig_ty[i]);
            sav_wr_u8(&w, (uint8_t)gs->mob_max_hp[i]);
        }
        sav_wr_u32(&w, (uint32_t)wep_n);
        (void)game_collect_dur_items(gs, &w);
    }

    if (w.err) {
        free(buf);
        return -1;
    }

    arc_savestate ss;
    arc_savestate_init(&ss);
    const char *leader = (hm->pc_name && hm->pc_name[0]) ? hm->pc_name : "The Living One";
    const char *loc = (hm->location_name && hm->location_name[0]) ? hm->location_name : "IFS Zephyr Crash Site";
    int portrait_id = gs->custom_mode ? gs->custom_race : gs->char_idx;
    if (portrait_id < 0 || portrait_id >= 12) portrait_id = 0;

    arc_gsi gsi = { 0 };
    gsi.version = 25;
    gsi.module_name = (arc_gsi_str){ "Arcanum", 7u };
    gsi.leader_name = (arc_gsi_str){ leader, strlen(leader) };
    gsi.map_id = (gs->active_map_id > 0) ? gs->active_map_id : 5000;
    gsi.game_time_days = hm->day > 0 ? hm->day : 1;
    int32_t safe_hour = (hm->hour >= 0 && hm->hour < 24) ? hm->hour : 0;
    int32_t safe_min = (hm->minute >= 0 && hm->minute < 60) ? hm->minute : 0;
    gsi.game_time_ms = ((safe_hour * 60 + safe_min) * 60) * 1000;
    gsi.leader_portrait_id = portrait_id;
    gsi.leader_level = hm->pc_level > 0 ? hm->pc_level : 1;
    gsi.leader_loc = (int64_t)(((uint64_t)(uint32_t)p1y << 32) | (uint64_t)(uint32_t)p1x);
    gsi.story_state = gs->camp.vmstate.story_state;
    gsi.display_name = (arc_gsi_str){ loc, strlen(loc) };

    arc_coop_sav coop_hdr = {
        ARC_COOP_SAV_MAGIC,
        ARC_COOP_SAV_VERSION,
        (uint8_t)(st->coop ? 1u : 0u),
        1u,
        { 0u, 0u }
    };

    arc_savestate_save_req sreq = { 0 };
    sreq.origin = ARC_SAVESTATE_P1;
    sreq.quest_store = &gs->camp.quests;
    sreq.coop_override = st->coop ? &coop_hdr : NULL;
    sreq.coop_gate = &gs->camp.coop_owned;

    int rc = arc_savestate_set_gsi(&ss, &gsi);
    if (rc == ARC_SAVESTATE_OK) {
        rc = arc_savestate_put_file(&ss, "arcport_session.sav", buf, w.pos);
    }
    if (rc == ARC_SAVESTATE_OK && gs->has_orig_save_base)
        rc = arc_savestate_preserve_entries(&ss, &gs->orig_save_base);
    if (rc == ARC_SAVESTATE_OK) {
        rc = arc_savestate_write_slot_dir(&ss, &sreq, gs->save_dir, slot_name);
    }

    arc_savestate_free(&ss);
    free(buf);

    if (rc == ARC_SAVESTATE_OK) {
        game_refresh_save_slots(gs);
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Saved campaign to Slot %d (%s).", slot_idx + 1, loc);
        hm->status_line = gs->status_buf;
        return 0;
    }

    snprintf(gs->status_buf, sizeof gs->status_buf,
             "Save to Slot %d failed (%d).", slot_idx + 1, rc);
    hm->status_line = gs->status_buf;
    return -1;
}

/* ARC-23: case-insensitive basename compare of two map dirs ("maps\<map>"
 * engine form or any path — separators '/' and '\'). */
static int game_map_dir_same(const char *a, const char *b)
{
    if (!a || !b) return 0;
    const char *ba = a, *bb = b;
    for (const char *p = a; *p; p++) {
        if (*p == '/' || *p == '\\') ba = p + 1;
    }
    for (const char *p = b; *p; p++) {
        if (*p == '/' || *p == '\\') bb = p + 1;
    }
    size_t la = strlen(ba), lb = strlen(bb);
    if (la == 0 || la != lb) return 0;
    for (size_t i = 0; i < la; i++) {
        char ca = ba[i], cb = bb[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return 1;
}

/* ARC-12/ARC-23 (Audit #6 + rest): restore the ORIGINAL-engine state from a
 * real .gsi/.tfai/.tfaf slot (one without the port's arcport_session.sav
 * sidecar). Quest/story flags were already bridged while reading the slot
 * (data2.sav -> quest store, GSI story -> vmstate). This routine rebuilds
 * the saved DYNAMIC instances (mobile.mdy) of the LOADED map onto the live
 * scene — art/proto resolved through the same prototype registry the map
 * loader uses, HP from the same per-proto pool (ARC-03). Fail-closed
 * surface (ARC-23, fmt-save.md §10/§17): every save part the port cannot
 * verifiably apply is handed back through *plan_out so the load path
 * REPORTS it (counts only — never a payload/map name) instead of silently
 * dropping it: mobile.md static diffs (unset-bit semantics unverified —
 * spike SV-MD), TimeEvent.dat/Anim.dat (layout unverified — SV-ANIM/
 * SV-TIMEEVENT), and the party's V2 SAR runtime state incl. PC inventories
 * (opaque — SV-MDY). Non-clean records (bad object headers, fmt-save.md
 * §16.1) are skipped, never fatal. Returns the restored instance count;
 * *malformed_out receives the skipped-record count. */
static int game_restore_original_state(real_map_window_state *st,
                                       const arc_savestate *ss,
                                       size_t *malformed_out,
                                       size_t *applied_out, size_t *unmatched_out, size_t *skipped_out,
                                       arc_savestate_restore_plan *plan_out)
{
    arc_game_session *gs = &st->game;
    arc_real_map_vfs_scene *rms_vfs = &st->rms_vfs;
    /* The campaign host loads one fixed scenario map; matching the saved
     * per-map state against that dir keeps other maps' committed state
     * unapplied (fmt-save.md §10 step 4). Which map the PARTY was saved on
     * is detected separately by the caller (ARC-23) — it gates the
     * leader-position teleport, not this per-map instance restore. */
    static const char map_dir[] = "maps\\arcanum1-024-fixed";
    if (malformed_out) {
        *malformed_out = 0;
    }
    if (applied_out) *applied_out = 0;
    if (unmatched_out) *unmatched_out = 0;
    if (skipped_out) *skipped_out = 0;
    if (plan_out) {
        memset(plan_out, 0, sizeof *plan_out);
    }

    arc_savestate_restore_plan plan;
    if (arc_savestate_build_restore_plan(ss, map_dir, &plan) != ARC_SAVESTATE_OK) {
        return 0;
    }
    if (malformed_out) {
        *malformed_out = plan.md_bad;
    }
    if (plan_out) {
        memcpy(plan_out, &plan, sizeof *plan_out);
    }

    if (!map_dir[0] || !rms_vfs->loader) {
        return 0; /* no live scene to attach instances to */
    }
    size_t md_count = 0, md_skipped = 0, applied = 0, unmatched = 0;
    size_t spawned = 0;
    int32_t md_hp_pts[ARC_GAME_MAX_MOBS], md_hp_adj[ARC_GAME_MAX_MOBS], md_hp_dmg[ARC_GAME_MAX_MOBS];
    int32_t md_hp_base[ARC_GAME_MAX_MOBS];
    uint16_t md_hp_mask[ARC_GAME_MAX_MOBS];
    memset(md_hp_pts, 0, sizeof md_hp_pts);
    memset(md_hp_adj, 0, sizeof md_hp_adj);
    memset(md_hp_dmg, 0, sizeof md_hp_dmg);
    memset(md_hp_base, 0, sizeof md_hp_base);
    memset(md_hp_mask, 0, sizeof md_hp_mask);
    for (size_t i = 0; i < ss->entry_count; i++) {
        const arc_savestate_entry *se = &ss->entries[i];
        if (se->tag != ARC_TFAI_FILE || !se->name || !se->payload) {
            continue;
        }
        if (strcasecmp(se->name, "mobile.mdy") != 0) {
            continue;
        }
        const char *vpath = se->path ? se->path : se->name;
        if (arc_save_classify(vpath) != ARC_SAVE_MAPSTATE) {
            continue;
        }
        if (!arc_savestate_path_is_active_map(vpath, map_dir)) {
            continue; /* committed state of another map: not applied here */
        }
        if (spawned >= ARC_SAVESTATE_RESTORE_MAX_SPAWNS) {
            break; /* plan cap (gate P2-1): one bounded batch per load */
        }

        arc_save_mdy *mdy = NULL;
        (void)arc_save_mdy_parse(se->payload, se->payload_len, NULL, NULL, &mdy);
        if (!mdy) {
            continue;
        }
        size_t mdy_len = 0;
        const uint8_t *mdy_base = arc_save_mdy_bytes(mdy, &mdy_len);
        size_t n = arc_save_mdy_count(mdy);
        for (size_t k = 0; k < n; k++) {
            arc_obj o;
            if (arc_save_mdy_object_at(mdy, k, &o) != ARC_FMT_OK) {
                continue;
            }
            if (rms_vfs->mob_count >= ARC_GAME_MAX_MOBS ||
                spawned >= ARC_SAVESTATE_RESTORE_MAX_SPAWNS) {
                break;
            }
            arc_map_obj_fields fields;
            if (arc_map_resolve_obj_fields(gs->protos_ref, &o,
                                           mdy_base, mdy_len, &fields) != ARC_FMT_OK ||
                !fields.location_present || !fields.aid_resolved ||
                fields.aid == 0 || fields.is_not_drawn) {
                continue; /* undrawable/undecodable instance: skip, keep going */
            }
            int32_t proto_num = 0;
            (void)arc_pro_objectid_proto_number(&o.proto_id, &proto_num);
            int idx = arc_real_map_vfs_scene_spawn_mob(rms_vfs, fields.aid,
                                                       fields.tile_x, fields.tile_y,
                                                       fields.object_type,
                                                       fields.object_flags,
                                                       proto_num);
            if (idx < 0 || (size_t)idx >= ARC_GAME_MAX_MOBS) {
                continue;
            }
            rms_vfs->mob_meta[idx].object_id = o.object_id;
            rms_vfs->mob_meta[idx].has_object_id = (uint8_t)oid_is_nonnull(&o.object_id);
            /* Restore gameplay and dialogue metadata through the same
             * exported resolvers the map loader uses (gate P2-2). */
            rms_vfs->mob_meta[idx].dialog_script_id =
                arc_map_extract_dialog_script_id(gs->protos_ref, &o, mdy_base, mdy_len);
            arc_map_gameplay_fields gp;
            if (arc_map_resolve_gameplay_fields(gs->protos_ref, &o,
                                                mdy_base, mdy_len, &gp) == ARC_FMT_OK) {
                rms_vfs->mob_meta[idx].inven_source = gp.inven_source;
                rms_vfs->mob_meta[idx].retail_price_mult = gp.retail_price_mult;
                if (gp.description_id > 0) {
                    rms_vfs->mob_meta[idx].name_id = gp.description_id;
                }
                rms_vfs->mob_meta[idx].lock_difficulty = gp.lock_difficulty;
                rms_vfs->mob_meta[idx].key_id = gp.key_id;
                rms_vfs->mob_meta[idx].reaction_base = gp.reaction_base;
            }
            gs->mob_orig_aid[idx] = fields.aid;
            gs->mob_orig_tx[idx]  = fields.tile_x;
            gs->mob_orig_ty[idx]  = fields.tile_y;
            gs->mob_ai_id[idx] = arc_campaign_mob_ai_id((uint32_t)idx); /* ARC-32 */
            md_hp_base[idx] = game_combat_mob_max_hp(gs, proto_num);
            md_hp_mask[idx] = 8u;
            for (size_t pi = 0; pi < o.prop_count; ++pi) {
                const arc_pro_prop *p = &o.props[pi];
                if (!p->present || p->type != ARC_PRO_WT_INT32) continue;
                if (p->bit == 26u) { md_hp_pts[idx] = p->v.i32; md_hp_mask[idx] |= 1u; }
                else if (p->bit == 27u) { md_hp_adj[idx] = p->v.i32; md_hp_mask[idx] |= 2u; }
                else if (p->bit == 28u) { md_hp_dmg[idx] = p->v.i32; md_hp_mask[idx] |= 4u; }
                else if (p->bit == 64u && (o.object_type == 1u || o.object_type == 2u)) {
                    rms_vfs->mob_meta[idx].lock_flags = (uint32_t)p->v.i32;
                    gs->mob_unlocked[idx] = ((uint32_t)p->v.i32 & 1u) ? 0u : 1u;
                }
            }
            int64_t base_hp = (md_hp_mask[idx] & 1u) ? (int64_t)md_hp_pts[idx] : (int64_t)md_hp_base[idx];
            if (md_hp_mask[idx] & 2u) base_hp += (int64_t)md_hp_adj[idx];
            gs->mob_max_hp[idx] = (int8_t)(base_hp < 1 ? 1 : base_hp > 127 ? 127 : base_hp);
            if (is_mob_initial_corpse(&rms_vfs->mob_meta[idx])) {
                md_hp_mask[idx] |= 16u;
                if ((rms_vfs->mob_meta[idx].object_flags & (ARC_OBJ_FLAG_EXTINCT | ARC_OBJ_FLAG_FLAT)) != 0u)
                    md_hp_mask[idx] |= 256u;
                uint32_t mdy_atype = rms_vfs->mob_meta[idx].art_id >> 28;
                uint32_t mdy_anim = (rms_vfs->mob_meta[idx].art_id >> 6) & 0x1Fu;
                if (rms_vfs->mob_meta[idx].object_type == ARC_OBJ_TYPE_NPC &&
                    (mdy_atype == 2u || mdy_atype == 12u || mdy_atype == 13u) &&
                    (mdy_anim == 7u || mdy_anim >= 12u))
                    md_hp_mask[idx] |= 512u;
                gs->mob_hp[idx] = 0; /* saved corpse stays a corpse (P2-3) */
                set_mob_corpse_art(rms_vfs, (size_t)idx);
            } else {
                int64_t cur_hp = base_hp - ((md_hp_mask[idx] & 4u) ? (int64_t)md_hp_dmg[idx] : 0);
                if (cur_hp > base_hp) cur_hp = base_hp;
                if (cur_hp < 0) cur_hp = 0;
                if (cur_hp > 127) cur_hp = 127;
                gs->mob_hp[idx] = (int8_t)cur_hp;
                if (cur_hp == 0 && (rms_vfs->mob_meta[idx].object_type == ARC_OBJ_TYPE_NPC ||
                                    rms_vfs->mob_meta[idx].object_type == ARC_OBJ_TYPE_PC)) {
                    if (!(rms_vfs->mob_meta[idx].object_flags & ARC_OBJ_FLAG_FLAT)) md_hp_mask[idx] |= 32u;
                    set_mob_corpse_art(rms_vfs, (size_t)idx);
                }
            }
            spawned++;
        }
        arc_save_mdy_free(mdy);
    }
    arc_save_md_diff *diffs = calloc(ARC_SAVESTATE_MAX_MD_DIFFS, sizeof *diffs);
    if (!diffs) {
        if (skipped_out) *skipped_out = plan.md_records;
        return (int)spawned;
    }
    if (arc_savestate_extract_md_diffs(ss, map_dir, diffs, ARC_SAVESTATE_MAX_MD_DIFFS,
                                       &md_count, &md_skipped) != ARC_SAVESTATE_OK) {
        free(diffs);
        if (skipped_out) *skipped_out = plan.md_records;
        return (int)spawned;
    }
    for (size_t i = 0; i < md_count; ++i) {
        const arc_save_md_diff *d = &diffs[i];
        int any_field = d->has_location || d->has_current_aid || d->has_object_flags ||
                        d->has_hp_pts || d->has_hp_adj || d->has_hp_damage || d->has_lock_flags;
        if (!any_field) { ++md_skipped; continue; }
        size_t mi;
        for (mi = 0; mi < rms_vfs->mob_count && mi < ARC_GAME_MAX_MOBS; ++mi) {
            arc_map_mob_meta *m = &rms_vfs->mob_meta[mi];
            if (!m->has_object_id || m->object_id.oid_type != d->object_id.oid_type ||
                memcmp(m->object_id.raw + 8, d->object_id.raw + 8, 16) != 0) continue;
            arc_scene_obj *o = &rms_vfs->mob_objs[mi];
            if (!(md_hp_mask[mi] & 8u)) {
                md_hp_base[mi] = gs->mob_max_hp[mi] > 0 ? gs->mob_max_hp[mi] : game_combat_mob_max_hp(gs, m->proto_num);
                if (gs->mob_hp[mi] <= 0 && is_mob_initial_corpse(m)) md_hp_mask[mi] |= 16u;
                md_hp_mask[mi] |= 8u;
            }
            md_hp_mask[mi] |= 64u;
            if (d->has_location) { m->tx = o->tx = gs->mob_orig_tx[mi] = d->tile_x; m->ty = o->ty = gs->mob_orig_ty[mi] = d->tile_y; }
            if (d->has_current_aid) { gs->mob_orig_aid[mi] = d->current_aid; m->art_id = o->art_id = d->current_aid; md_hp_mask[mi] |= 512u; }
            if (d->has_object_flags) { md_hp_mask[mi] &= (uint16_t)~32u; md_hp_mask[mi] |= 256u; m->object_flags = d->object_flags; o->object_flags = d->object_flags | (o->object_flags & ARC_SCENE_OBJ_FLAG_BLEND_ADD); }
            if (d->has_hp_pts) { md_hp_pts[mi] = d->hp_pts; md_hp_mask[mi] |= 1u; }
            if (d->has_hp_adj) { md_hp_adj[mi] = d->hp_adj; md_hp_mask[mi] |= 2u; }
            if (d->has_hp_damage) { md_hp_dmg[mi] = d->hp_damage; md_hp_mask[mi] |= (4u | 128u); }
            if (d->has_lock_flags) { m->lock_flags = d->lock_flags; gs->mob_unlocked[mi] = (d->lock_flags & 1u) ? 0u : 1u; }
            break;
        }
        if (mi < rms_vfs->mob_count && mi < ARC_GAME_MAX_MOBS) ++applied; else ++unmatched;
    }
    for (size_t mi = 0; mi < rms_vfs->mob_count && mi < ARC_GAME_MAX_MOBS; ++mi) {
        if (!(md_hp_mask[mi] & 64u)) continue;
        arc_map_mob_meta *m = &rms_vfs->mob_meta[mi];
        arc_scene_obj *o = &rms_vfs->mob_objs[mi];
        arc_map_mob_meta probe = *m;
        if (gs->mob_orig_aid[mi]) probe.art_id = gs->mob_orig_aid[mi];
        if (md_hp_mask[mi] & 32u) probe.object_flags &= ~ARC_OBJ_FLAG_FLAT;
        int still_corpse = ((md_hp_mask[mi] & 16u) != 0u) && is_mob_initial_corpse(&probe);
        int64_t base_hp = (md_hp_mask[mi] & 1u) ? (int64_t)md_hp_pts[mi] : (int64_t)md_hp_base[mi];
        if (md_hp_mask[mi] & 2u) base_hp += (int64_t)md_hp_adj[mi];
        if (md_hp_mask[mi] & 3u)
            gs->mob_max_hp[mi] = (int8_t)(base_hp < 1 ? 1 : base_hp > 127 ? 127 : base_hp);
        int explicit_corpse_flags = (md_hp_mask[mi] & 256u) &&
            ((probe.object_flags & (ARC_OBJ_FLAG_EXTINCT | ARC_OBJ_FLAG_FLAT)) != 0u);
        uint32_t probe_atype = probe.art_id >> 28;
        uint32_t probe_anim = (probe.art_id >> 6) & 0x1Fu;
        int explicit_corpse_art = (md_hp_mask[mi] & 512u) &&
            (m->object_type == ARC_OBJ_TYPE_NPC) &&
            (probe_atype == 2u || probe_atype == 12u || probe_atype == 13u) &&
            (probe_anim == 7u || probe_anim >= 12u);
        int explicit_corpse = (m->object_type == ARC_OBJ_TYPE_NPC || m->object_type == ARC_OBJ_TYPE_PC) &&
            (explicit_corpse_flags || explicit_corpse_art);
        if (explicit_corpse || (still_corpse && !(md_hp_mask[mi] & 128u))) {
            gs->mob_hp[mi] = 0;
            if (m->object_type == ARC_OBJ_TYPE_NPC || m->object_type == ARC_OBJ_TYPE_PC)
                set_mob_corpse_art(rms_vfs, mi);
        } else if (md_hp_mask[mi] & 7u) {
            int64_t cur_hp = base_hp - ((md_hp_mask[mi] & 4u) ? (int64_t)md_hp_dmg[mi] : 0);
            if (cur_hp > base_hp) cur_hp = base_hp;
            if (cur_hp < 0) cur_hp = 0;
            if (cur_hp > 127) cur_hp = 127;
            gs->mob_hp[mi] = (int8_t)cur_hp;
            if (cur_hp == 0 && (m->object_type == ARC_OBJ_TYPE_NPC || m->object_type == ARC_OBJ_TYPE_PC)) {
                set_mob_corpse_art(rms_vfs, mi);
            } else if (cur_hp > 0) {
                if (md_hp_mask[mi] & 32u) {
                    m->object_flags &= ~ARC_OBJ_FLAG_FLAT;
                    o->object_flags &= ~ARC_OBJ_FLAG_FLAT;
                }
                if ((md_hp_mask[mi] & 16u) && !(md_hp_mask[mi] & 256u) &&
                    (m->object_type == ARC_OBJ_TYPE_NPC || m->object_type == ARC_OBJ_TYPE_PC)) {
                    m->object_flags &= ~(ARC_OBJ_FLAG_FLAT | ARC_OBJ_FLAG_EXTINCT);
                    o->object_flags &= ~(ARC_OBJ_FLAG_FLAT | ARC_OBJ_FLAG_EXTINCT);
                }
                uint32_t aid = gs->mob_orig_aid[mi] ? gs->mob_orig_aid[mi] : m->art_id;
                if ((md_hp_mask[mi] & 16u) && !(md_hp_mask[mi] & 512u) &&
                    (m->object_type == ARC_OBJ_TYPE_NPC || m->object_type == ARC_OBJ_TYPE_PC)) {
                    uint32_t atype = aid >> 28;
                    uint32_t anim = (aid >> 6) & 0x1Fu;
                    if ((atype == 2u || atype == 12u || atype == 13u) && (anim == 7u || anim >= 12u)) {
                        uint32_t rot = (aid >> 11) & 0x7u;
                        aid = (aid & ~0x0007FFC0u) | (rot << 11);
                    }
                }
                if (aid) {
                    gs->mob_orig_aid[mi] = aid;
                    m->art_id = o->art_id = aid;
                }
            }
        } else if (gs->mob_hp[mi] <= 0 &&
                   (m->object_type == ARC_OBJ_TYPE_NPC || m->object_type == ARC_OBJ_TYPE_PC)) {
            set_mob_corpse_art(rms_vfs, mi);
        }
    }
    free(diffs);
    if (applied_out) *applied_out = applied;
    if (unmatched_out) *unmatched_out = unmatched;
    if (skipped_out) *skipped_out = md_skipped;
    return (int)spawned;
}

static void sav_rd_skip(arc_sav_rd *r, size_t n)
{
    if (!r || r->err) return;
    if (n > r->len - r->pos) { r->err = 1; return; }
    r->pos += n;
}

static void game_free_prestaged_drops(arc_game_session *gs,
                                      game_ground_drop *drops,
                                      size_t count)
{
    if (!gs || !drops) return;
    for (size_t i = 0; i < count; i++) {
        if (gs->invw && drops[i].uid != 0) {
            int32_t h = arc_inv_find_uid(gs->invw, drops[i].uid);
            if (h != 0) {
                (void)arc_inv_remove(gs->invw, h);
                arc_inv_destroy(gs->invw, h);
            }
        }
        drops[i].uid = 0;
        drops[i].active = 0;
    }
}

static int game_prestage_sidecar_drops(real_map_window_state *st,
                                       const uint8_t *sidecar, size_t sidecar_len,
                                       game_inv_stage *pre_inv,
                                       game_ground_drop pre_drops[ARC_GAME_MAX_GROUND_DROPS],
                                       size_t *out_count, int *out_has_drp,
                                       size_t *out_start_pos, size_t *out_end_pos)
{
    if (pre_inv) memset(pre_inv, 0, sizeof *pre_inv);
    memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
    *out_count = 0;
    *out_has_drp = 0;
    *out_start_pos = 0;
    *out_end_pos = 0;
    if (!st || !pre_inv || !sidecar || sidecar_len < 8u) return 0;

    arc_sav_rd r = { sidecar, sidecar_len, 0, 0 };
    uint32_t magic = sav_rd_u32(&r);
    uint32_t ver = sav_rd_u32(&r);
    if (r.err || magic != ARC_SESSION_SAV_MAGIC || ver != ARC_SESSION_SAV_VERSION) return 0;

    sav_rd_skip(&r, 884u);
    if (r.err) return 0;
    uint32_t inv_n = sav_rd_u32(&r);
    if (inv_n > 12u) inv_n = 12u;
    sav_rd_skip(&r, 2852u);
    if (r.err) return 0;

    uint32_t mc = sav_rd_u32(&r);
    if (mc > ARC_GAME_MAX_MOBS) mc = ARC_GAME_MAX_MOBS;
    sav_rd_skip(&r, (size_t)mc * 2u);
    if (r.err) return 0;

    size_t vm_bytes = 8u + 4u +
        (size_t)ARC_VMSTATE_GLOBAL_VARS * 4u +
        (size_t)ARC_VMSTATE_GLOBAL_FLAG_WORDS * 4u + 4u +
        (size_t)ARC_VMSTATE_MAX_PCS * (4u +
            (size_t)ARC_VMSTATE_PC_VARS * 4u +
            (size_t)ARC_VMSTATE_PC_FLAG_WORDS * 4u);
    sav_rd_skip(&r, vm_bytes);
    if (r.err) return 0;

    if (r.pos + 4u <= r.len) {
        uint32_t gcnt = sav_rd_u32(&r);
        if (r.err || (size_t)gcnt > (r.len - r.pos) / 10u) return 0;
        r.pos += (size_t)gcnt * 10u;
        for (int p = 0; p < ARC_QUEST_MAX_PCS; p++) {
            uint32_t pcnt = sav_rd_u32(&r);
            if (r.err || (size_t)pcnt > (r.len - r.pos) / 10u) return 0;
            r.pos += (size_t)pcnt * 10u;
        }
        uint32_t rcnt = sav_rd_u32(&r);
        if (r.err || (size_t)rcnt > (r.len - r.pos) / 5u) return 0;
        r.pos += (size_t)rcnt * 5u;
        sav_rd_skip(&r, 4u);
        if (r.err) return 0;
    }
    if (r.pos + (size_t)ARC_MT_KNOWN_SCHEMATICS_BYTES <= r.len) {
        r.pos += (size_t)ARC_MT_KNOWN_SCHEMATICS_BYTES;
    }

    if (r.pos + 4u > r.len) return 0;
    uint32_t mn = sav_rd_u32(&r);
    if (r.err || mn != inv_n || mn > (uint32_t)GAME_INV_CAP) return 0;
    sav_rd_skip(&r, (size_t)mn * 8u);
    if (r.err) return 0;

    if (r.pos + 4u > r.len) return 0;
    uint32_t sc = sav_rd_u32(&r);
    if (r.err || sc > (uint32_t)ARC_GAME_SEC_LOOT_MAX ||
        (size_t)sc > (r.len - r.pos) / 8u) return 0;
    r.pos += (size_t)sc * 8u;

    if (r.pos + 4u > r.len) return 0;
    uint32_t tn = sav_rd_u32(&r);
    if (r.err || tn > (uint32_t)ARC_TRAVEL_MOB_SAVE_MAX ||
        (size_t)tn > (r.len - r.pos) / 14u) return 0;
    r.pos += (size_t)tn * 14u;

    sav_rd_skip(&r, sizeof st->game.sec_looted_legacy + 8u);
    if (r.err) return 0;

    const size_t dlg_trailer_bytes =
        4u + 4u + 4u + 8u + 8u + 4u +
        (64u * 4u) + (256u * 4u) +
        4u + (64u * 4u) + (64u * 16u * 4u);
    if (r.pos + dlg_trailer_bytes > r.len) return 0;
    if (sav_rd_u32(&r) != ARC_SESSION_DLG_TRAILER_MAGIC || r.err) return 0;
    sav_rd_skip(&r, dlg_trailer_bytes - 4u);

    if (r.err || r.pos + 4u + 9u * 68u > r.len) return 0;
    if (sav_rd_u32(&r) != ARC_SESSION_EQ9_TRAILER_MAGIC || r.err) return 0;
    sav_rd_skip(&r, 9u * 68u);

    size_t drp_start = r.pos;
    if (r.err || r.pos + 8u > r.len) return 0;
    uint32_t dmagic = sav_rd_u32(&r);
    uint32_t drop_n = sav_rd_u32(&r);
    int is_drp2 = (dmagic == ARC_SESSION_DRP2_TRAILER_MAGIC);
    int is_drp1 = (dmagic == ARC_SESSION_DRP1_TRAILER_MAGIC);
    if (!is_drp2 && !is_drp1) return 0;
    if (r.err || drop_n > ARC_GAME_MAX_GROUND_DROPS ||
        (is_drp1 && r.pos + (size_t)drop_n * 88u > r.len)) {
        return -1;
    }

    size_t gi = 0;
    for (uint32_t i = 0; i < drop_n; i++) {
        if (r.pos + 88u > r.len) {
            game_inv_stage_free(pre_inv);
            memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
            return -1;
        }
        int32_t pro_id = sav_rd_i32(&r);
        int32_t qty = sav_rd_i32(&r);
        int32_t map_id = sav_rd_i32(&r);
        int32_t tx = sav_rd_i32(&r);
        int32_t ty = sav_rd_i32(&r);
        uint32_t has_inst = sav_rd_u32(&r);
        char name[64] = { 0 };
        sav_rd_str(&r, name, sizeof name, 64);
        uint32_t obj_type = (qty > 1) ? ARC_ITEM_AMMO : ARC_ITEM_GENERIC;
        uint32_t flags = 0u, raw_len = 0u;
        int32_t weight = 0, base_worth = 0, magic_worth = 0, charges = 0;
        const uint8_t *raw_ptr = NULL;
        if (is_drp2 && has_inst) {
            if (r.pos + 28u > r.len) {
                game_inv_stage_free(pre_inv);
                memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
                return -1;
            }
            obj_type = sav_rd_u32(&r);
            flags = sav_rd_u32(&r);
            weight = sav_rd_i32(&r);
            base_worth = sav_rd_i32(&r);
            magic_worth = sav_rd_i32(&r);
            charges = sav_rd_i32(&r);
            raw_len = sav_rd_u32(&r);
            if (r.err || raw_len > 65536u ||
                r.pos + (size_t)raw_len > r.len) {
                game_inv_stage_free(pre_inv);
                memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
                return -1;
            }
            raw_ptr = r.buf + r.pos;
            r.pos += (size_t)raw_len;
        }
        if (r.err || name[0] == '\0' || qty < 1 || tx < 0 || ty < 0 ||
            tx > 1000000 || ty > 1000000) {
            game_inv_stage_free(pre_inv);
            memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
            return -1;
        }
        int32_t eff_map = (map_id > 0) ? map_id : 5000;
        if (eff_map == 5000 && st->rms_vfs.loader) {
            uint64_t mw = arc_map_loader_width(st->rms_vfs.loader);
            uint64_t mh = arc_map_loader_height(st->rms_vfs.loader);
            if (mw > 0 && mh > 0 &&
                ((uint64_t)tx >= mw || (uint64_t)ty >= mh)) {
                game_inv_stage_free(pre_inv);
                memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
                return -1;
            }
        }
        uint32_t duid = 0;
        if (has_inst) {
            if (!is_drp2 && pro_id == 0) {
                game_inv_stage_free(pre_inv);
                memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
                return -1;
            }
            duid = game_inv_stage_spawn_free_full(
                pre_inv, pro_id, obj_type, qty, flags, weight,
                base_worth, magic_worth, charges,
                raw_ptr, (size_t)raw_len, is_drp2);
            if (duid == 0) {
                game_inv_stage_free(pre_inv);
                memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
                return -1;
            }
            int32_t dh = arc_inv_find_uid(pre_inv->invw, duid);
            if (dh == 0 || arc_inv_quantity(pre_inv->invw, dh) != qty) {
                game_inv_stage_free(pre_inv);
                memset(pre_drops, 0, sizeof(game_ground_drop) * ARC_GAME_MAX_GROUND_DROPS);
                return -1;
            }
        }
        pre_drops[gi].uid = duid;
        pre_drops[gi].pro_id = pro_id;
        pre_drops[gi].qty = qty;
        pre_drops[gi].map_id = eff_map;
        pre_drops[gi].tx = tx;
        pre_drops[gi].ty = ty;
        memcpy(pre_drops[gi].name, name, sizeof name);
        pre_drops[gi++].active = 1;
    }

    *out_count = gi;
    *out_has_drp = 1;
    *out_start_pos = drp_start;
    *out_end_pos = r.pos;
    return 0;
}

/* Read into the preflight state or the live state after preflight succeeds. */
static int game_read_mtmn_entries(arc_sav_rd *r, arc_mt_state *mt)
{
    uint32_t maint_count = sav_rd_u32(r);
    if (r->err || maint_count > (uint32_t)(ARC_MT_MAX_CRITTERS * ARC_MT_MAX_MAINTAINED) ||
        (size_t)maint_count > (r->len - r->pos) / 72u) return 0;
    for (uint32_t i = 0; i < maint_count; i++) {
        uint32_t cid = sav_rd_u32(r);
        arc_mt_maintained m = {0};
        m.spell_index = sav_rd_i32(r);
        m.target_id = sav_rd_u32(r);
        m.maintain_cost = sav_rd_i32(r);
        m.effect_id = sav_rd_i32(r);
        m.fx_kind = sav_rd_i32(r);
        m.magnitude = sav_rd_i32(r);
        m.dmg_type = sav_rd_i32(r);
        m.no_resist = sav_rd_i32(r);
        m.link_n = sav_rd_u32(r);
        for (uint32_t li = 0; li < 8u; li++) m.link_ids[li] = sav_rd_u32(r);
        if (r->err || m.link_n > 8u) return 0;
        arc_mt_critter *mc = arc_mt_critter_get(mt, cid);
        if (!mc) return 0;
        int mi = 0;
        while (mi < ARC_MT_MAX_MAINTAINED && mc->maintained[mi].active) mi++;
        if (mi == ARC_MT_MAX_MAINTAINED) return 0;
        m.active = 1;
        mc->maintained[mi] = m;
    }
    return 1;
}

static int game_validate_mtef_trailer(const uint8_t *buf, size_t len, size_t pos)
{
    arc_sav_rd r = { buf, len, pos, 0 };
    if (pos > len || len - pos < 4u) return 1;
    if (sav_rd_u32(&r) != ARC_SESSION_MTEF_TRAILER_MAGIC) return 1;
    uint32_t crit_count = sav_rd_u32(&r);
    if (r.err || crit_count > ARC_MT_MAX_CRITTERS ||
        (size_t)crit_count > (r.len - r.pos) / 16u) return 0;
    arc_mt_state *tmp = calloc(1, sizeof *tmp);
    if (!tmp) return 0;
    arc_mt_state_init(tmp, ARC_MT_FLOOR_BLOCK, 0);
    int ok = 1;
    for (uint32_t i = 0; i < crit_count; i++) {
        uint32_t cid = sav_rd_u32(&r);
        int32_t fatigue = sav_rd_i32(&r);
        int32_t aptitude = sav_rd_i32(&r);
        int32_t resist = sav_rd_i32(&r);
        if (cid == 0 || arc_mt_critter_add(tmp, cid, fatigue, aptitude) != ARC_MT_OK) {
            ok = 0;
            break;
        }
        arc_mt_critter_get(tmp, cid)->resist_threshold = resist;
    }
    uint32_t eff_count = ok ? sav_rd_u32(&r) : 0u;
    if (r.err || (size_t)eff_count > (r.len - r.pos) / 20u) ok = 0;
    for (uint32_t i = 0; ok && i < eff_count; i++) {
        uint32_t cid = sav_rd_u32(&r);
        arc_mt_effect eff = {0};
        eff.effect_id = sav_rd_i32(&r);
        eff.spell_index = sav_rd_i32(&r);
        eff.caster_id = sav_rd_u32(&r);
        eff.duration_kind = sav_rd_i32(&r);
        eff.active = 1;
        if (!arc_mt_critter_get(tmp, cid) ||
            arc_mt_add_effect(tmp, cid, &eff) != ARC_MT_OK) {
            ok = 0;
            break;
        }
    }
    /* Absent MTMN means empty maintained slots; MTEF/MTMN ship together in v2.0.0. */
    if (ok && r.pos < r.len) {
        if (r.len - r.pos < 8u || sav_rd_u32(&r) != ARC_SESSION_MTMN_TRAILER_MAGIC) {
            ok = 0;
        } else {
            ok = game_read_mtmn_entries(&r, tmp);
        }
    }
    if (ok && r.pos < r.len) {
        if (r.len - r.pos < 8u ||
            sav_rd_u32(&r) != ARC_SESSION_MOBX_TRAILER_MAGIC) {
            ok = 0;
        } else {
            uint32_t mc = sav_rd_u32(&r);
            if (r.err || mc > ARC_GAME_MAX_MOBS ||
                (size_t)mc * 70u > r.len - r.pos) {
                ok = 0;
            } else {
                r.pos += (size_t)mc * 70u;
                uint32_t wn = sav_rd_u32(&r);
                if (r.err || wn > 4096u ||
                    (size_t)wn * 12u != r.len - r.pos) ok = 0;
                else r.pos += (size_t)wn * 12u;
            }
        }
    }
    free(tmp);
    return ok;
}

static int game_validate_sidecar_core(const uint8_t *sidecar, size_t sidecar_len)
{
    if (!sidecar || sidecar_len < 8u) return 0;
    arc_sav_rd r = { sidecar, sidecar_len, 0, 0 };
    if (sav_rd_u32(&r) != ARC_SESSION_SAV_MAGIC ||
        sav_rd_u32(&r) != ARC_SESSION_SAV_VERSION || r.err) return 0;

    arc_sav_rd coords = r;
    sav_rd_skip(&coords, 92u); /* Coordinates occupy bytes 100 through 123. */
    int32_t p1x = sav_rd_i32(&coords);
    int32_t p1y = sav_rd_i32(&coords);
    int32_t p2x = sav_rd_i32(&coords);
    int32_t p2y = sav_rd_i32(&coords);
    int32_t center_tx = sav_rd_i32(&coords);
    int32_t center_ty = sav_rd_i32(&coords);
    if (coords.err || p1x < 0 || p1x > 500000 || p1y < 0 || p1y > 500000 ||
        p2x < -1 || p2x > 500000 || p2y < -1 || p2y > 500000 ||
        center_tx < 0 || center_tx > 500000 || center_ty < 0 || center_ty > 500000) return 0;

    arc_sav_rd clock = r;
    sav_rd_skip(&clock, 160u);
    int32_t day = sav_rd_i32(&clock);
    int32_t hour = sav_rd_i32(&clock);
    int32_t minute = sav_rd_i32(&clock);
    if (clock.err || sidecar_len < 180u || day < 0 || day > 10000000 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59) return 0;

    sav_rd_skip(&r, 884u);
    uint32_t inv_n = sav_rd_u32(&r);
    if (inv_n > 12u) inv_n = 12u;
    sav_rd_skip(&r, 2852u);
    uint32_t mc = sav_rd_u32(&r);
    if (mc > ARC_GAME_MAX_MOBS) mc = ARC_GAME_MAX_MOBS;
    sav_rd_skip(&r, (size_t)mc * 2u);
    size_t vm_bytes = 8u + 4u +
        (size_t)ARC_VMSTATE_GLOBAL_VARS * 4u +
        (size_t)ARC_VMSTATE_GLOBAL_FLAG_WORDS * 4u + 4u +
        (size_t)ARC_VMSTATE_MAX_PCS * (4u +
            (size_t)ARC_VMSTATE_PC_VARS * 4u +
            (size_t)ARC_VMSTATE_PC_FLAG_WORDS * 4u);
    sav_rd_skip(&r, vm_bytes);
    if (r.err) return 0;

    if (r.len - r.pos >= 4u) {
        uint32_t gcnt = sav_rd_u32(&r);
        if (r.err || (size_t)gcnt > (r.len - r.pos) / 10u) return 0;
        r.pos += (size_t)gcnt * 10u;
        for (int p = 0; p < ARC_QUEST_MAX_PCS; p++) {
            uint32_t pcnt = sav_rd_u32(&r);
            if (r.err || (size_t)pcnt > (r.len - r.pos) / 10u) return 0;
            r.pos += (size_t)pcnt * 10u;
        }
        uint32_t rcnt = sav_rd_u32(&r);
        if (r.err || (size_t)rcnt > (r.len - r.pos) / 5u) return 0;
        r.pos += (size_t)rcnt * 5u;
        sav_rd_skip(&r, 4u); /* quest story state */
    }
    if (r.err) return 0;

    /* Follow the optional trailer chain, accepting absent legacy trailers but
     * rejecting a present malformed or truncated inventory manifest. */
    if (r.len - r.pos < (size_t)ARC_MT_KNOWN_SCHEMATICS_BYTES) return 1;
    r.pos += (size_t)ARC_MT_KNOWN_SCHEMATICS_BYTES;
    if (r.len - r.pos < 4u) return (r.len == r.pos) ? 1 : 0;
    uint32_t mn = sav_rd_u32(&r);
    if (mn != inv_n || mn > (uint32_t)GAME_INV_CAP ||
        (size_t)mn > (r.len - r.pos) / 8u) return 0;
    r.pos += (size_t)mn * 8u;
    if (r.len - r.pos < 4u) return 1;
    uint32_t sc = sav_rd_u32(&r);
    if (sc > (uint32_t)ARC_GAME_SEC_LOOT_MAX ||
        (size_t)sc > (r.len - r.pos) / 8u) return 1;
    r.pos += (size_t)sc * 8u;
    if (r.len - r.pos < 4u) return 1;
    uint32_t tn = sav_rd_u32(&r);
    if (tn > (uint32_t)ARC_TRAVEL_MOB_SAVE_MAX ||
        (size_t)tn > (r.len - r.pos) / 14u) return 1;
    r.pos += (size_t)tn * 14u;
    if (r.len - r.pos < 256u + 8u) return 1;
    r.pos += 256u + 8u;
    const size_t dlg_bytes = 4u + 4u + 4u + 8u + 8u + 4u +
        64u * 4u + 256u * 4u + 4u + 64u * 4u + 64u * 16u * 4u;
    if (r.len - r.pos < dlg_bytes ||
        sav_rd_u32(&r) != ARC_SESSION_DLG_TRAILER_MAGIC) return 1;
    r.pos += dlg_bytes - 4u;
    if (r.len - r.pos < 4u + 9u * 68u ||
        sav_rd_u32(&r) != ARC_SESSION_EQ9_TRAILER_MAGIC) return 1;
    r.pos += 9u * 68u;
    if (r.len - r.pos < 8u) return 1;
    uint32_t dmagic = sav_rd_u32(&r);
    uint32_t drops = sav_rd_u32(&r);
    if ((dmagic != ARC_SESSION_DRP1_TRAILER_MAGIC &&
         dmagic != ARC_SESSION_DRP2_TRAILER_MAGIC) ||
        drops > ARC_GAME_MAX_GROUND_DROPS) return 1;
    for (uint32_t i = 0; i < drops; i++) {
        if (r.len - r.pos < 88u) return 1;
        r.pos += 20u;
        uint32_t has_inst = sav_rd_u32(&r);
        r.pos += 64u;
        if (dmagic == ARC_SESSION_DRP2_TRAILER_MAGIC && has_inst) {
            if (r.len - r.pos < 28u) return 1;
            r.pos += 24u;
            uint32_t raw_len = sav_rd_u32(&r);
            if (raw_len > 65536u || (size_t)raw_len > r.len - r.pos) return 1;
            r.pos += (size_t)raw_len;
        }
    }
    if (r.len - r.pos < 8u || sav_rd_u32(&r) != ARC_SESSION_DLGX_TRAILER_MAGIC) return 1;
    uint32_t xcount = sav_rd_u32(&r);
    if (xcount > ARC_GAME_DLG_LFLAG_EXT_MAX ||
        (size_t)xcount > (r.len - r.pos) / 84u) return 1;
    r.pos += (size_t)xcount * 84u;
    if (r.len - r.pos < 24u || sav_rd_u32(&r) != ARC_SESSION_CMB2_TRAILER_MAGIC) return 1;
    r.pos += 16u;
    uint32_t mf_cnt = sav_rd_u32(&r);
    if (mf_cnt > ARC_GAME_MAX_MOBS || (size_t)mf_cnt > r.len - r.pos) return 1;
    r.pos += (size_t)mf_cnt;
    if (r.len - r.pos >= 12u) {
        arc_sav_rd curse = r;
        if (sav_rd_u32(&curse) == ARC_SESSION_CURSE_TRAILER_MAGIC) r.pos += 12u;
    }
    return game_validate_mtef_trailer(sidecar, sidecar_len, r.pos);
}

static int game_load_slot(real_map_window_state *st, int slot_idx)
{
    if (!st || slot_idx < 0 || slot_idx >= 5) return -1;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    arc_real_map_scene *rms = &st->rms_vfs.rms;
    char slot_name[32];
    slot_name_for_idx(slot_idx, slot_name, sizeof slot_name);

    arc_savestate ss;
    arc_savestate_init(&ss);
    arc_quest_store *tmp_quests = (arc_quest_store *)calloc(1, sizeof *tmp_quests);
    saved_mobx_t *saved_mobx = (saved_mobx_t *)calloc(ARC_GAME_MAX_MOBS, sizeof *saved_mobx);
    if (!tmp_quests || !saved_mobx) {
        free(tmp_quests);
        free(saved_mobx);
        arc_savestate_free(&ss);
        return -1;
    }
    *tmp_quests = gs->camp.quests;
    arc_savestate_load_req lreq = { 0 };
    lreq.origin = ARC_SAVESTATE_P1;
    lreq.force_single_player = st->coop ? 0 : 1;
    lreq.quest_store = tmp_quests;
    lreq.coop_gate = &gs->camp.coop_owned;

    int rc = arc_savestate_read_slot_dir(&ss, gs->save_dir, slot_name, &lreq);
    if (rc != ARC_SAVESTATE_OK) {
        free(tmp_quests);
        free(saved_mobx);
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Load Slot %d failed (%d).", slot_idx + 1, rc);
        hm->status_line = gs->status_buf;
        arc_savestate_free(&ss);
        return -1;
    }

    game_inv_stage pre_inv = { 0 };
    game_ground_drop pre_drops[ARC_GAME_MAX_GROUND_DROPS];
    size_t pre_drop_n = 0;
    int pre_has_drp = 0;
    size_t pre_drp_start = 0, pre_drp_end = 0;
    const uint8_t *pre_sc = NULL;
    size_t pre_sc_len = 0;
    int has_sidecar = arc_savestate_find_file(&ss, "arcport_session.sav", &pre_sc, &pre_sc_len) == ARC_SAVESTATE_OK;
    if (has_sidecar && !game_validate_sidecar_core(pre_sc, pre_sc_len)) {
        game_inv_stage_free(&pre_inv);
        free(tmp_quests);
        free(saved_mobx);
        arc_savestate_free(&ss);
        return -1;
    }
    if (has_sidecar &&
        game_prestage_sidecar_drops(st, pre_sc, pre_sc_len, &pre_inv, pre_drops,
                                    &pre_drop_n, &pre_has_drp,
                                    &pre_drp_start, &pre_drp_end) < 0) {
        game_inv_stage_free(&pre_inv);
        free(tmp_quests);
        free(saved_mobx);
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Load Slot %d failed: could not restore dropped items.", slot_idx + 1);
        hm->status_line = gs->status_buf;
        arc_savestate_free(&ss);
        return -1;
    }

    int keep_orig_base = ss.has_guid_dat;
    for (size_t i = 0; !keep_orig_base && i < ss.entry_count; ++i) {
        const arc_savestate_entry *se = &ss.entries[i];
        if (se->tag == ARC_TFAI_DIR) { keep_orig_base = 1; continue; }
        if (se->tag != ARC_TFAI_FILE || !se->name) continue;
        const char *base = se->name;
        const char *slash = strrchr(base, '/');
        const char *backslash = strrchr(base, '\\');
        if (slash && slash + 1 > base) base = slash + 1;
        if (backslash && backslash + 1 > base) base = backslash + 1;
        if (strcasecmp(base, "arcport_session.sav") != 0 &&
            strcasecmp(base, "coop.sav") != 0 &&
            strcasecmp(base, "data2.sav") != 0) keep_orig_base = 1;
    }
    arc_savestate new_base;
    if (keep_orig_base) {
        arc_savestate_init(&new_base);
        rc = arc_savestate_preserve_entries(&new_base, &ss);
        if (rc != ARC_SAVESTATE_OK) {
            game_free_prestaged_drops(gs, pre_drops, pre_drop_n);
            game_inv_stage_free(&pre_inv); free(tmp_quests); free(saved_mobx); arc_savestate_free(&ss);
            arc_savestate_free(&new_base); return -1;
        }
    }
    if (gs->has_orig_save_base) arc_savestate_free(&gs->orig_save_base);
    gs->has_orig_save_base = 0;
    if (keep_orig_base) {
        gs->orig_save_base = new_base; gs->has_orig_save_base = 1;
    }
    gs->camp.quests = *tmp_quests;
    free(tmp_quests);

    game_close_all_modals(st);

    /* ARC-11 (gate r3): a load ALWAYS starts a new timeline — reset the
     * persistent travel stores here, before ANY load path below runs (valid
     * sidecar or gsi-only fallback), so no state from
     * the previously loaded session survives into this one. Dynamic-spawn
     * markers reset too: the reload below repopulates slots from map data. */
    /* The live rms_vfs scene stays on maps\\arcanum1-024-fixed (map_id 5000)
     * across loads, so keep active_map_id tied to the scene, independent
     * of any unverified or other-map save header. */
    gs->active_map_id = 5000;
    arc_fow_reset(&gs->fow);
    gs->sec_looted_count = 0;
    gs->p1_called_shot = 0; gs->p1_prowling = 0;
    gs->virgil_joined = 0; gs->p1_always_run = 0u;
    gs->eq_weapon_hp_uid = 0; gs->eq_weapon_hp = 0; gs->eq_weapon_max_hp = 0;
    gs->overload_step_accum = 0;
    gs->world_clock_accum_ms = 0;
    gs->fatigue_regen_accum_ms = 0;
    gs->hp_regen_accum_ms = 0;
    gs->virgil_heal_cd_ms = 0u;
    gs->pc_poison_ticks = 0u;
    gs->pc_poison_accum_ms = 0u;
    hm->pc_poisoned = 0;
    gs->pc_unconscious = 0u;
    hm->pc_unconscious = 0;
    gs->pc_bonus_hp_cp = 0u;
    gs->pc_bonus_ft_cp = 0u;
    hm->maintained_spell_count = 0;
    memset(gs->floats, 0, sizeof gs->floats);
    memset(gs->mob_unlocked, 0, sizeof gs->mob_unlocked);
    memset(gs->mob_pickpocketed, 0, sizeof gs->mob_pickpocketed);
    memset(gs->mob_trap_spotted, 0, sizeof gs->mob_trap_spotted);
    memset(gs->mob_trap_disarmed, 0, sizeof gs->mob_trap_disarmed);
    memset(gs->sec_looted_legacy, 0, sizeof gs->sec_looted_legacy);
    game_equipment_slot slots[9];
    game_equipment_slots(gs, hm, slots);
    for (int e = 0; e < 9; e++) {
        game_clear_equipment_slot(gs, hm, rms, slots, e);
    }
    game_clear_ground_drops(gs);
    if (pre_inv.invw) {
        game_inv_stage_adopt(gs, &pre_inv);
    }
    arc_travel_mob_store_reset(&s_travel_mobs);
    s_travel_j_active = 0; /* ARC-22: a load drops any suspended journey  */
    s_travel_enc_active = 0; /* ARC-31: ...and its live ambush fight      */
    s_travel_enc_n = 0;
    memset(gs->mob_dyn, 0, sizeof gs->mob_dyn);
    gs->pc_alignment = 0;
    gs->world_map_discovered_mask = 1u;
    gs->reputations_mask = 0u;
    gs->blessings_mask = 0u;
    gs->curses_mask = 0u;
    memset(gs->camp.mt_state.critters, 0, sizeof gs->camp.mt_state.critters);
    gs->dlg_met_count = 0;
    memset(gs->dlg_met_ids, 0, sizeof gs->dlg_met_ids);
    memset(gs->dlg_gflags, 0, sizeof gs->dlg_gflags);
    gs->dlg_lflag_count = 0;
    game_clear_dlg_lflag_ext(gs);
    memset(gs->dlg_lflag_ids, 0, sizeof gs->dlg_lflag_ids);
    memset(gs->dlg_lflags, 0, sizeof gs->dlg_lflags);
    memset(gs->dlg_gvars, 0, sizeof gs->dlg_gvars);
    memset(gs->dlg_lvars, 0, sizeof gs->dlg_lvars);
    gs->active_dlg_mob_idx = -1;
    gs->townmap_cached_scale = 0;
    gs->townmap_dirty = 1;

    int p1x = 92958, p1y = 82592, p2x = 92957, p2y = 82591;
    int ctx = 92958, cty = 82592;
    uint32_t p1_rot = 4u, p2_rot = 2u;
    int skip_mob_active = 1;
    int original_save = 0; /* ARC-12: original-engine slot (no sidecar) */
    int mtef_restored = 0;
    char arc23_note[128] = { 0 }; /* ARC-23: active-map/position fallback notes */
    int8_t *saved_hp = NULL;
    uint8_t *saved_looted = NULL;
    size_t saved_mob_count = 0;
    uint8_t *saved_mob_flags = NULL;
    size_t saved_mob_flags_n = 0;
    size_t saved_mobx_n = 0;
    int has_saved_mobx = 0;
    uint8_t saved_pc_unconscious = 0u;

    const uint8_t *sidecar = NULL;
    size_t sidecar_len = 0;
    if (arc_savestate_find_file(&ss, "arcport_session.sav", &sidecar, &sidecar_len) == ARC_SAVESTATE_OK &&
        sidecar && sidecar_len >= 8u) {
        arc_sav_rd r = { sidecar, sidecar_len, 0, 0 };
        uint32_t magic = sav_rd_u32(&r);
        uint32_t ver = sav_rd_u32(&r);
        if (magic == ARC_SESSION_SAV_MAGIC && ver == ARC_SESSION_SAV_VERSION) {
            gs->char_idx = sav_rd_i32(&r);
            gs->custom_mode = sav_rd_i32(&r);
            gs->custom_race = sav_rd_i32(&r);
            gs->custom_bg = sav_rd_i32(&r);
            sav_rd_str(&r, gs->custom_name, sizeof gs->custom_name, 64);
            gs->virgil_met = sav_rd_i32(&r);
            gs->dlg_reaction = sav_rd_i32(&r);
            hm->follower_cmd_state = sav_rd_i32(&r);

            game_apply_selected_character(gs, &st->rms_vfs.rms, hm);

            p1x = sav_rd_i32(&r);
            p1y = sav_rd_i32(&r);
            p2x = sav_rd_i32(&r);
            p2y = sav_rd_i32(&r);
            ctx = sav_rd_i32(&r);
            cty = sav_rd_i32(&r);
            p1_rot = sav_rd_u32(&r);
            p2_rot = sav_rd_u32(&r);
            skip_mob_active = sav_rd_i32(&r);

            hm->hp = sav_rd_i32(&r);
            hm->max_hp = sav_rd_i32(&r);
            hm->fatigue = sav_rd_i32(&r);
            hm->max_fatigue = sav_rd_i32(&r);
            hm->ap = sav_rd_i32(&r);
            hm->max_ap = sav_rd_i32(&r);
            hm->aptitude = sav_rd_i32(&r);
            hm->pc_aptitude = sav_rd_i32(&r);
            hm->day = sav_rd_i32(&r);
            hm->hour = sav_rd_i32(&r);
            hm->minute = sav_rd_i32(&r);
            hm->combat_tb = sav_rd_i32(&r);
            int compact_flag = sav_rd_i32(&r);
            st->hud.layout.cfg.compact_ui = compact_flag ? 1 : 0;
            hm->p2_hp = sav_rd_i32(&r);
            hm->p2_max_hp = sav_rd_i32(&r);
            hm->pc_level = sav_rd_i32(&r);
            if (hm->pc_level < 1) hm->pc_level = 1;
            if (hm->pc_level > 1000000) hm->pc_level = 1000000;
            hm->pc_xp = sav_rd_i32(&r);
            hm->pc_gold = sav_rd_i32(&r);
            hm->pc_char_points = sav_rd_i32(&r);
            hm->fate_points = sav_rd_i32(&r);
            hm->virgil_reaction = gs->dlg_reaction;
            {
                int64_t nx = arc_prog_xp_for_level(game_prog_rules_for(gs),
                                                   (hm->pc_level > 0 ? hm->pc_level : 1) + 1);
                if (nx > 0 && nx <= INT32_MAX) hm->pc_next_xp = (int32_t)nx;
            }
            hm->barter_merchant_gold = sav_rd_i32(&r);
            for (int i = 0; i < 8; i++) hm->pc_stats[i] = sav_rd_i32(&r);
            for (int i = 0; i < 16; i++) hm->pc_skill_ranks[i] = sav_rd_i32(&r);
            for (int i = 0; i < 8; i++) hm->pc_tech_ranks[i] = sav_rd_i32(&r);
            for (int i = 0; i < 16; i++) hm->pc_spell_ranks[i] = sav_rd_i32(&r);

            sav_rd_str(&r, gs->pc_name_buf, sizeof gs->pc_name_buf, 64);
            sav_rd_str(&r, gs->pc_race_bg_buf, sizeof gs->pc_race_bg_buf, 96);
            sav_rd_str(&r, gs->location_buf, sizeof gs->location_buf, 64);
            sav_rd_str(&r, gs->eq_weapon_buf, sizeof gs->eq_weapon_buf, 64);
            sav_rd_str(&r, gs->eq_armor_buf, sizeof gs->eq_armor_buf, 64);
            sav_rd_str(&r, gs->eq_boots_buf, sizeof gs->eq_boots_buf, 64);
            sav_rd_str(&r, gs->eq_ring_buf, sizeof gs->eq_ring_buf, 64);
            hm->pc_name = gs->pc_name_buf[0] ? gs->pc_name_buf : "The Living One";
            hm->pc_race_bg = gs->pc_race_bg_buf[0] ? gs->pc_race_bg_buf : "Human";
            hm->location_name = gs->location_buf[0] ? gs->location_buf : "Arcanum";
            hm->eq_weapon = gs->eq_weapon_buf[0] ? gs->eq_weapon_buf : NULL;
            hm->eq_armor = gs->eq_armor_buf[0] ? gs->eq_armor_buf : NULL;
            hm->eq_boots = gs->eq_boots_buf[0] ? gs->eq_boots_buf : NULL;
            hm->eq_ring = gs->eq_ring_buf[0] ? gs->eq_ring_buf : NULL;

            uint32_t inv_n = sav_rd_u32(&r);
            if (inv_n > 12u) inv_n = 12u;
            hm->inv_count = (size_t)inv_n;
            for (uint32_t i = 0; i < 12u; i++) {
                sav_rd_str(&r, gs->inv_bufs[i], sizeof gs->inv_bufs[i], 64);
                hm->inv_items[i] = (i < inv_n) ? gs->inv_bufs[i] : NULL;
            }
            for (int i = 0; i < 8; i++) gs->shop_bought[i] = sav_rd_i32(&r);
            for (int i = 0; i < 128; i++) gs->dlg_gflags[i] = sav_rd_u32(&r);
            gs->dlg_lflag_count = sav_rd_i32(&r);
            if (gs->dlg_lflag_count < 0) gs->dlg_lflag_count = 0;
            if (gs->dlg_lflag_count > 64) gs->dlg_lflag_count = 64;
            for (int i = 0; i < 64; i++) gs->dlg_lflag_ids[i] = sav_rd_i32(&r);
            for (int i = 0; i < 64; i++) {
                for (int j = 0; j < 4; j++) gs->dlg_lflags[i][j] = sav_rd_u32(&r);
            }
            uint8_t sec_legacy[256];
            sav_rd_bytes(&r, sec_legacy, sizeof sec_legacy); /* ARC-11 legacy
                * hash mirror — armed as a read-only fallback BY ORIGIN
                * below, so a legacy save never un-loots its containers
                 * while pure new-format saves never re-introduce the 8-bit
                 * slot aliasing; new looting writes coordinates only */

            uint32_t mc = sav_rd_u32(&r);
            if (mc > ARC_GAME_MAX_MOBS) mc = ARC_GAME_MAX_MOBS;
            if (mc > 0u) {
                saved_hp = (int8_t *)calloc(mc, sizeof *saved_hp);
                saved_looted = (uint8_t *)calloc(mc, sizeof *saved_looted);
                saved_mob_count = (size_t)mc;
            }
            for (uint32_t i = 0; i < mc; i++) {
                int8_t hp_v = (int8_t)sav_rd_u8(&r);
                uint8_t lt_v = sav_rd_u8(&r);
                if (saved_hp) saved_hp[i] = hp_v;
                if (saved_looted) saved_looted[i] = lt_v;
            }

            gs->camp.sim_time_ms = sav_rd_u64(&r);
            gs->camp.vmstate.story_state = sav_rd_i32(&r);
            for (int i = 0; i < ARC_VMSTATE_GLOBAL_VARS; i++) {
                gs->camp.vmstate.global_vars[i] = sav_rd_i32(&r);
            }
            for (int i = 0; i < ARC_VMSTATE_GLOBAL_FLAG_WORDS; i++) {
                gs->camp.vmstate.global_flags[i] = sav_rd_u32(&r);
            }
            gs->camp.vmstate.active_pc = (unsigned)sav_rd_u32(&r);
            if (gs->camp.vmstate.active_pc >= ARC_VMSTATE_MAX_PCS) {
                gs->camp.vmstate.active_pc = 0;
            }
            for (int p = 0; p < ARC_VMSTATE_MAX_PCS; p++) {
                gs->camp.vmstate.pc_handle[p] = sav_rd_i32(&r);
                for (int i = 0; i < ARC_VMSTATE_PC_VARS; i++) {
                    gs->camp.vmstate.pc_vars[p][i] = sav_rd_i32(&r);
                }
                for (int i = 0; i < ARC_VMSTATE_PC_FLAG_WORDS; i++) {
                    gs->camp.vmstate.pc_flags[p][i] = sav_rd_u32(&r);
                }
            }

            if (!r.err && r.pos + 4u <= r.len) do {
                uint32_t gcnt = sav_rd_u32(&r);
                if (r.err || (size_t)gcnt > (r.len - r.pos) / 10u) { r.err = 1; break; }
                uint32_t gmax = (uint32_t)(sizeof gs->camp.quests.global_quests /
                                           sizeof gs->camp.quests.global_quests[0]);
                gs->camp.quests.global_count = (gcnt <= gmax) ? gcnt : gmax;
                for (uint32_t i = 0; i < gcnt && !r.err; i++) {
                    int32_t qid = sav_rd_i32(&r);
                    int32_t qst = sav_rd_i32(&r);
                    uint8_t qbo = sav_rd_u8(&r);
                    uint8_t qdi = sav_rd_u8(&r);
                    if (i < gmax) {
                        gs->camp.quests.global_quests[i].id = qid;
                        gs->camp.quests.global_quests[i].state = qst;
                        gs->camp.quests.global_quests[i].botched = qbo;
                        gs->camp.quests.global_quests[i].dirty = qdi;
                    }
                }
                for (int p = 0; p < ARC_QUEST_MAX_PCS; p++) {
                    uint32_t pcnt = sav_rd_u32(&r);
                    if (r.err || (size_t)pcnt > (r.len - r.pos) / 10u) { r.err = 1; break; }
                    uint32_t pmax = (uint32_t)(sizeof gs->camp.quests.pc_quests[p] /
                                               sizeof gs->camp.quests.pc_quests[p][0]);
                    gs->camp.quests.pc_count[p] = (pcnt <= pmax) ? pcnt : pmax;
                    for (uint32_t i = 0; i < pcnt && !r.err; i++) {
                        int32_t qid = sav_rd_i32(&r);
                        int32_t qst = sav_rd_i32(&r);
                        uint8_t qbo = sav_rd_u8(&r);
                        uint8_t qdi = sav_rd_u8(&r);
                        if (i < pmax) {
                            gs->camp.quests.pc_quests[p][i].id = qid;
                            gs->camp.quests.pc_quests[p][i].state = qst;
                            gs->camp.quests.pc_quests[p][i].botched = qbo;
                            gs->camp.quests.pc_quests[p][i].dirty = qdi;
                        }
                    }
                }
                uint32_t rcnt = sav_rd_u32(&r);
                if (r.err || (size_t)rcnt > (r.len - r.pos) / 5u) { r.err = 1; break; }
                uint32_t rmax = (uint32_t)(sizeof gs->camp.quests.rumors /
                                           sizeof gs->camp.quests.rumors[0]);
                gs->camp.quests.rumor_count = (rcnt <= rmax) ? rcnt : rmax;
                for (uint32_t i = 0; i < rcnt && !r.err; i++) {
                    int32_t rid = sav_rd_i32(&r);
                    uint8_t rst = sav_rd_u8(&r);
                    if (i < rmax) {
                        gs->camp.quests.rumors[i].id = rid;
                        gs->camp.quests.rumors[i].state = rst;
                    }
                }
                gs->camp.quests.story_state = sav_rd_i32(&r);
            } while (0);
            if (r.err) {
                free(saved_hp);
                free(saved_looted);
                free(saved_mobx);
                if (pre_drop_n > 0) game_free_prestaged_drops(gs, pre_drops, pre_drop_n);
                game_inv_stage_free(&pre_inv);
                arc_savestate_free(&ss);
                return -1;
            }
            /* ARC-10: optional trailing learned-schematic bitmap. Present
             * -> authoritative restore (even an explicitly empty one);
             * absent (legacy save) -> reset to the base-manual defaults.
             * Both mark the bootstrap done so the world init never
             * re-seeds over a loaded state. */
            if (!r.err) {
                if (r.pos + (size_t)ARC_MT_KNOWN_SCHEMATICS_BYTES <= (size_t)r.len) {
                    uint8_t kbuf[ARC_MT_KNOWN_SCHEMATICS_BYTES];
                    sav_rd_bytes(&r, kbuf, sizeof kbuf);
                    if (!r.err) {
                        (void)arc_mt_unpack_known_schematics(&gs->camp.mt_state,
                                                             kbuf, sizeof kbuf);
                        gs->mt_schem_seeded = 1;
                    }
                } else {
                    memset(gs->camp.mt_state.known_schematics, 0,
                           sizeof gs->camp.mt_state.known_schematics);
                    for (int i = 1; i <= GAME_SCHEMATIC_COUNT; i++) {
                        (void)arc_mt_learn_schematic(&gs->camp.mt_state, i);
                    }
                    gs->mt_schem_seeded = 1;
                }
            }

            /* ARC-11 (gate r4): trailer-parse gate — set to 0 whenever a
             * preceding optional section is REJECTED without consuming its
             * records (the read cursor then sits on unread bytes that must
             * never be reinterpreted as a later manifest). */
            int arc11_trailers_ok = 1;

            /* ARC-10 (review r3 P1): rebuild REAL pack instances from the
             * persisted per-slot foundations (optional trailing manifest —
             * saves without it keep the legacy name-only behavior). The
             * saved manifest is the authority: pre-existing pack instances
             * are dropped first, then one instance per pro!=0 slot is
             * spawned in view order and re-linked to the view uid slot. */
            if (!r.err && r.pos + 4u <= (size_t)r.len) {
                uint32_t mn = sav_rd_u32(&r);
                if (!r.err && (mn != (uint32_t)hm->inv_count ||
                               mn > (uint32_t)GAME_INV_CAP)) {
                    /* Corrupted / inconsistent manifest count (it must
                     * mirror the restored view EXACTLY — the writer emits
                     * one entry per view slot): no trustworthy instance
                     * restore, drop to the cleared legacy state so no
                     * invisible off-view instances appear (pre-commit
                     * gate findings). The manifest records stay unread —
                     * stop ARC-11 trailer parsing (gate r4). */
                    game_items_clear_pack_state(gs);
                    arc11_trailers_ok = 0;
                }
                if (!r.err && mn == (uint32_t)hm->inv_count &&
                    mn <= (uint32_t)GAME_INV_CAP) {
                    int32_t pro[GAME_INV_CAP];
                    int32_t qty[GAME_INV_CAP];
                    for (uint32_t i = 0; i < mn; i++) {
                        pro[i] = sav_rd_i32(&r);
                        qty[i] = sav_rd_i32(&r);
                    }
                    /* The saved manifest is the authority: clear stale pack
                     * state FIRST and unconditionally — a truncated read
                     * must degrade to the cleared legacy state, never keep
                     * stale instances craftable (pre-commit gate). */
                    game_items_clear_pack_state(gs);
                    if (!r.err) {
                        for (uint32_t i = 0; i < mn; i++) {
                            if (pro[i] == 0) {
                                gs->inv_uids[i] = 0; /* legacy name-only slot */
                                continue;
                            }
                            /* Stacked slots restore on a stackable
                             * foundation; any failure degrades to a plain
                             * single instance of the same foundation. */
                            uint32_t uid = 0;
                            if (qty[i] > 1) {
                                uid = game_item_spawn_stacked(gs, GAME_ITEMS_PC,
                                                              pro[i], qty[i]);
                            }
                            if (uid == 0) {
                                uid = game_item_spawn(gs, GAME_ITEMS_PC,
                                                      pro[i]);
                            }
                            gs->inv_uids[i] = uid; /* 0 = failed slot */
                        }
                        /* ARC-20 (review P2/r6..r8): NO auto-rebind of the
                         * equipment identity on load. The save format does
                         * not persist WHICH instance was wielded, and every
                         * census heuristic (restored instances r3, declared
                         * manifest r6, unresolvable-pro refusal r7) left a
                         * path where a spare weapon silently inherited the
                         * equipped slot while the persisted display claimed
                         * another weapon. Identity that cannot be PROVEN is
                         * dropped instead: uid stays 0, and the
                         * game_load_slot tail invariant clears the display
                         * (one inventory use re-wields). */
                        gs->eq_weapon_uid = 0;
                    }
                }
            } else if (!r.err) {
                /* Legacy save without the manifest: the restored NAME view
                 * is the authority — drop stale pre-existing instances and
                 * uid links so they can neither craft nor unlink unrelated
                 * restored rows (review r4 P2). */
                game_items_clear_pack_state(gs);
            }

            /* ARC-11: optional trailing full-coordinate sector-loot
             * manifest (authoritative). Validated as a whole before a
             * single record is applied (dedup runs with the legacy fallback
             * still unarmed, so it can never poison this restore). The
             * 256-byte hash mirror arms the read-only legacy fallback ONLY
             * for bits no restored coordinate explains — i.e. true legacy
             * saves (no manifest), corrupt manifests, and re-saves that
             * inherited legacy flags — so those containers stay looted
             * across any number of save/load round trips while pure
             * new-format saves never re-introduce hash aliasing. A
             * MALFORMED manifest also stops all further trailer parsing —
             * leftover bytes must never be reinterpreted as the next
             * manifest. */

            if (arc11_trailers_ok && !r.err && r.pos + 4u <= (size_t)r.len) {
                uint32_t sc = sav_rd_u32(&r);
                if (!r.err && sc <= (uint32_t)ARC_GAME_SEC_LOOT_MAX &&
                    r.pos + (size_t)sc * 8u <= (size_t)r.len) {
                    for (uint32_t i = 0; i < sc; i++) {
                        int32_t lx = sav_rd_i32(&r);
                        int32_t ly = sav_rd_i32(&r);
                        if (!r.err && !game_sec_looted(gs, lx, ly)) {
                            game_sec_loot_mark(gs, lx, ly);
                        }
                    }
                } else {
                    arc11_trailers_ok = 0;
                }
            }
            /* ARC-11: optional trailing travel-mob manifest — restored into
             * the identity-keyed store (already reset above, before the
             * sidecar branching). The writer emits records newest-first;
             * they are re-applied oldest-first so the store keeps FIFO age
             * order (forget_oldest evicts index 0 = the oldest). */
            if (arc11_trailers_ok && !r.err && r.pos + 4u <= (size_t)r.len) {
                uint32_t tn = sav_rd_u32(&r);
                if (!r.err && tn <= ARC_TRAVEL_MOB_SAVE_MAX &&
                    r.pos + (size_t)tn * 14u <= (size_t)r.len) {
                    int32_t aids[ARC_TRAVEL_MOB_SAVE_MAX];
                    int32_t ttx[ARC_TRAVEL_MOB_SAVE_MAX];
                    int32_t tty[ARC_TRAVEL_MOB_SAVE_MAX];
                    int8_t hps[ARC_TRAVEL_MOB_SAVE_MAX];
                    uint8_t lots[ARC_TRAVEL_MOB_SAVE_MAX];
                    for (uint32_t i = 0; i < tn && !r.err; i++) {
                        aids[i] = (int32_t)sav_rd_u32(&r);
                        ttx[i] = sav_rd_i32(&r);
                        tty[i] = sav_rd_i32(&r);
                        hps[i] = (int8_t)sav_rd_u8(&r);
                        lots[i] = sav_rd_u8(&r);
                    }
                    for (int64_t i = (int64_t)tn - 1; i >= 0; i--) {
                        (void)arc_travel_mob_store_upsert(&s_travel_mobs,
                                                          aids[i], ttx[i],
                                                          tty[i], hps[i],
                                                          lots[i]);
                    }
                } else if (!r.err) {
                    /* rejected manifest: its records stay unread — nothing
                     * after this point may be reinterpreted as the loot
                     * bitmap (pre-commit gate) */
                    arc11_trailers_ok = 0;
                }
            }

            /* ARC-11: the legacy loot flags restore VERBATIM from the
             * trailing 256-byte blob — no inference from the hash mirror
             * (pre-commit gate: a bit sharing a slot with a saved
             * coordinate belongs to BOTH and must survive the round trip
             * exactly). Absent blob (true legacy save) -> the mirror IS
             * the legacy state; a rejected earlier manifest or a partial
             * blob (corrupt) -> fail-safe to the same mirror fallback,
             * never unread manifest records. */
            int arc20_eq_read_ok = 0;   /* ARC-20 (r13): the equipment
             * trailer is readable ONLY after the bitmap was consumed
             * COMPLETELY - leftover partial-blob bytes must never alias
             * the trailing eq_slot u32. */
            if (arc11_trailers_ok && !r.err &&
                r.pos + sizeof gs->sec_looted_legacy <= (size_t)r.len) {
                sav_rd_bytes(&r, gs->sec_looted_legacy,
                             sizeof gs->sec_looted_legacy);
                if (!r.err) arc20_eq_read_ok = 1;
            } else if (!r.err) {
                memcpy(gs->sec_looted_legacy, sec_legacy, sizeof sec_legacy);
            }

            /* ARC-20 (pre-commit gate): trailing equipped-weapon slot —
             * optional; STRICTLY validated before rebinding (slot bound,
             * restored instance uid, resolvable WEAPON-kind .pro). Every
             * other outcome (legacy save without the field, malformed
             * stream, rejected trailer, failed or foreign restore) clears
             * uid AND display: a spare weapon can never inherit the
             * equipped slot, and the display never claims an unproven
             * binding. */
            gs->eq_weapon_uid = 0;
            hm->eq_weapon = NULL;
            gs->eq_weapon_buf[0] = '\0';
            if (arc20_eq_read_ok && arc11_trailers_ok && !r.err &&
                r.pos + 4u <= (size_t)r.len) {
                uint32_t eq_slot = sav_rd_u32(&r);
                if (!r.err && eq_slot < (uint32_t)GAME_INV_CAP && (size_t)eq_slot < hm->inv_count &&
                    gs->invw && gs->inv_uids[eq_slot] != 0) {
                    int32_t eh = arc_inv_find_uid(gs->invw,
                                                  gs->inv_uids[eq_slot]);
                    arc_map_gameplay_fields egf;
                    memset(&egf, 0, sizeof egf);
                    if (eh != 0 &&
                        game_resolve_gameplay_fields(
                            gs,
                            arc_inv_pro_id(gs->invw, eh), &egf) ==
                            ARC_FMT_OK &&
                        egf.object_type == ARC_OBJ_TYPE_WEAPON) {
#if ARCPORT_HAVE_SDL
                        if (game_inv_wield_uid_slot(gs, gs->inv_uids[eq_slot], 0)) {
#endif
                        gs->eq_weapon_uid = gs->inv_uids[eq_slot];
                        if (hm->inv_items[eq_slot]) {
                            snprintf(gs->eq_weapon_buf,
                                     sizeof gs->eq_weapon_buf, "%s",
                                     hm->inv_items[eq_slot]);
                            hm->eq_weapon = gs->eq_weapon_buf;
                        }
#if ARCPORT_HAVE_SDL
                        }
#endif
                    }
                }
            }

            /* ARC-21: trailing fate-pending bitmask — optional trailer
             * after the eq slot, readable only while the trailer chain is
             * intact (the ARC-20 anti-aliasing rules apply: leftover
             * partial-blob bytes must never alias this u32). A legacy or
             * short stream leaves nothing pending. */
            hm->fate_pending = 0;
            if (arc20_eq_read_ok && !r.err &&
                r.pos + 4u <= (size_t)r.len) {
                uint32_t fpend = sav_rd_u32(&r);
                if (!r.err) hm->fate_pending = fpend & 0xFFFu;
            }

            /* Extended dialogue variables, reputations, blessings, met NPCs & map mask */
            int dlg_trailer_ok = 0;
            {
                const size_t dlg_trailer_bytes =
                    4u + 4u + 4u + 8u + 8u + 4u +
                    (64u * 4u) + (256u * 4u) +
                    4u + (64u * 4u) + (64u * 16u * 4u);
                if (arc20_eq_read_ok && arc11_trailers_ok && !r.err &&
                    r.pos + dlg_trailer_bytes <= (size_t)r.len) {
                    uint32_t dmagic = sav_rd_u32(&r);
                    if (!r.err && dmagic == ARC_SESSION_DLG_TRAILER_MAGIC) {
                        int align_v = (int)sav_rd_i32(&r);
                        uint32_t wm_mask = sav_rd_u32(&r);
                        uint64_t rep_mask = sav_rd_u64(&r);
                        uint64_t bls_mask = sav_rd_u64(&r);
                        int met_n = (int)sav_rd_i32(&r);
                        if (met_n < 0) met_n = 0;
                        if (met_n > 64) met_n = 64;
                        int32_t met_ids[64];
                        int32_t gvars_tmp[256];
                        int32_t lf_ids[64];
                        int32_t lvars_tmp[64][16];
                        for (int i = 0; i < 64; i++) met_ids[i] = sav_rd_i32(&r);
                        for (int i = 0; i < 256; i++) gvars_tmp[i] = sav_rd_i32(&r);
                        int32_t lfc = sav_rd_i32(&r);
                        if (lfc < 0) lfc = 0;
                        if (lfc > 64) lfc = 64;
                        for (int i = 0; i < 64; i++) lf_ids[i] = sav_rd_i32(&r);
                        for (int i = 0; i < 64; i++) {
                            for (int j = 0; j < 16; j++) lvars_tmp[i][j] = sav_rd_i32(&r);
                        }
                        if (!r.err) {
                            dlg_trailer_ok = 1;
                            gs->pc_alignment = align_v;
                            gs->world_map_discovered_mask = wm_mask;
                            gs->reputations_mask = rep_mask;
                            gs->blessings_mask = bls_mask;
                            gs->dlg_met_count = met_n;
                            memcpy(gs->dlg_met_ids, met_ids, sizeof gs->dlg_met_ids);
                            memcpy(gs->dlg_gvars, gvars_tmp, sizeof gs->dlg_gvars);
                            for (int i = 0; i < lfc; i++) {
                                int32_t sid = lf_ids[i];
                                if (sid <= 0) continue;
                                int dst = -1;
                                for (int k = 0; k < gs->dlg_lflag_count && k < 64; k++) {
                                    if (gs->dlg_lflag_ids[k] == sid) {
                                        dst = k;
                                        break;
                                    }
                                }
                                if (dst < 0) {
                                    if (gs->dlg_lflag_count < 64) {
                                        dst = gs->dlg_lflag_count++;
                                        gs->dlg_lflag_ids[dst] = sid;
                                        memset(gs->dlg_lflags[dst], 0, sizeof gs->dlg_lflags[dst]);
                                    } else {
                                        continue;
                                    }
                                }
                                memcpy(gs->dlg_lvars[dst], lvars_tmp[i], sizeof gs->dlg_lvars[dst]);
                            }
                        }
                    }
                }
            }

            int eq9_trailer_ok = 0;
            if (arc20_eq_read_ok && arc11_trailers_ok && dlg_trailer_ok &&
                !r.err && r.pos + 4u + 9u * 68u <= (size_t)r.len) {
                uint32_t emagic = sav_rd_u32(&r);
                uint32_t eslots[9];
                char enames[9][64] = {{0}};
                for (int e = 0; e < 9; e++) {
                    eslots[e] = sav_rd_u32(&r);
                    sav_rd_str(&r, enames[e], sizeof enames[e], 64);
                }
                if (!r.err && emagic == ARC_SESSION_EQ9_TRAILER_MAGIC) {
                    eq9_trailer_ok = 1;
                    uint8_t used_inv[GAME_INV_CAP] = { 0 };
                    static const uint8_t slot_coverage[9] = { 0, 0, 4, 5, 5, 2, 3, 1, 6 };
                    uint32_t default_arm_idx = (rms->p1_base_aid >> 20) & 0xFu;
                    for (int e = 0; e < 9; e++) {
                        game_clear_equipment_slot(gs, hm, rms, slots, e);
                    }
                    for (int e = 0; e < 9; e++) {
                        uint32_t slot = eslots[e];
                        if (slot < (uint32_t)GAME_INV_CAP && (size_t)slot < hm->inv_count) {
                            if (used_inv[slot] || !hm->inv_items[slot]) continue;
                            int rest_eq = -1;
                            uint32_t rest_arm = 0;
                            int need_fb = 0;
                            if (gs->invw && gs->inv_uids[slot] != 0) {
                                uint32_t uid = gs->inv_uids[slot];
                                int32_t h = arc_inv_find_uid(gs->invw, uid);
                                arc_map_gameplay_fields gf = { 0 };
                                int pro_ok = (h != 0 &&
                                    game_resolve_gameplay_fields(gs,
                                        arc_inv_pro_id(gs->invw, h), &gf) == ARC_FMT_OK);
                                if (h == 0) continue;
                                if (e == 0) {
                                    if (!pro_ok || gf.object_type != ARC_OBJ_TYPE_WEAPON) continue;
                                } else if (pro_ok) {
                                    if (gf.object_type != ARC_OBJ_TYPE_ARMOR) continue;
                                    uint32_t cov = (gf.item_inv_aid >> 14) & 7u;
                                    if (e == 1 && cov >= 1u && cov <= 6u) continue;
                                    if (e >= 2 && cov != slot_coverage[e]) continue;
                                } else if (enames[e][0] == '\0' ||
                                           strcmp(hm->inv_items[slot], enames[e]) != 0) {
                                    continue;
                                }

                                *slots[e].uid = uid;
                                slots[e].buf[0] = '\0';
                                *slots[e].name = hm->inv_items[slot];
                                used_inv[slot] = 1;
                                if (e == 0) {
                                    uint32_t nib = 4u;
                                    int wc = game_classify_weapon(&gf);
                                    if (wc == GAME_WCLASS_BOW) nib = 8u;
                                    else if (wc == GAME_WCLASS_FIREARM) nib = (gf.weapon_range >= 16) ? 10u : 9u;
                                    else if (wc == GAME_WCLASS_THROWING) nib = 2u;
                                    else if (gf.weapon_dmg_max > 0 && gf.weapon_dmg_max <= 6) nib = 2u;
                                    else if (gf.weapon_dmg_max > 12) nib = 3u;
                                    rms->p1_base_aid = (rms->p1_base_aid & ~0xFu) | nib;
                                } else if (!pro_ok) {
                                    need_fb = 1;
                                } else if (e == 1) {
                                    uint32_t sub = (gf.item_inv_aid >> 6) & 0xFu;
                                    if (gf.has_armor_stats) hm->pc_ac = gf.armor_ac_adj;
                                    rest_eq = 1;
                                    rest_arm = (sub >= 1u && sub <= 8u) ? sub : 2u;
                                } else if (e == 7) {
                                    rest_eq = 7;
                                }
                            } else if (gs->inv_uids[slot] == 0 && e >= 1 && enames[e][0] != '\0' &&
                                       strcmp(hm->inv_items[slot], enames[e]) == 0) {
                                /* ARC-20: e == 0 weapon stays strictly UID-backed (enforced at common tail & test_game_gate). */
                                *slots[e].uid = 0;
                                slots[e].buf[0] = '\0';
                                *slots[e].name = hm->inv_items[slot];
                                used_inv[slot] = 1;
                                need_fb = 1;
                            }
                            if (need_fb) {
                                if (e == 1) {
                                    hm->pc_ac = game_fallback_armor_ac(enames[1]);
                                    rest_eq = 1;
                                    rest_arm = default_arm_idx ? default_arm_idx : 2u;
                                    if (strstr(enames[1], "Plate")) rest_arm = 4u;
                                    else if (strstr(enames[1], "Chain")) rest_arm = 3u;
                                    else if (strstr(enames[1], "Jacket") || strstr(enames[1], "Leather")) rest_arm = 2u;
                                } else if (e == 7) {
                                    rest_eq = 7;
                                }
                            }
                            if (rest_eq == 1 && gs->vfs_borrowed) {
                                uint32_t fb = default_arm_idx ? default_arm_idx : 2u;
                                uint32_t tries[3] = { rest_arm, 2u, fb };
                                for (int ti = 0; ti < 3; ti++) {
                                    uint32_t cand = (rms->p1_base_aid & ~(0xFu << 20)) | (tries[ti] << 20);
                                    arc_objaid_result cres;
                                    if (arc_objaid_resolve(&rms->objaid_tables, cand,
                                            game_vfs_exists_cb, gs->vfs_borrowed, &cres) == ARC_FMT_OK &&
                                        cres.file_exists) {
                                        rms->p1_base_aid = cand;
                                        break;
                                    }
                                }
                            } else if (rest_eq == 7 && gs->vfs_borrowed) {
                                uint32_t cand = rms->p1_base_aid | (1u << 19);
                                arc_objaid_result cres;
                                if (arc_objaid_resolve(&rms->objaid_tables, cand,
                                        game_vfs_exists_cb, gs->vfs_borrowed, &cres) == ARC_FMT_OK &&
                                    cres.file_exists) {
                                    rms->p1_base_aid = cand;
                                }
                            }
                        }
                    }
                }
                game_recalc_pc_equipment_stats(gs, hm, NULL);
            }
            if (!eq9_trailer_ok) {
                uint8_t used_inv[GAME_INV_CAP] = { 0 };
                size_t inv_lim = hm->inv_count < GAME_INV_CAP ? hm->inv_count : GAME_INV_CAP;
                static const uint8_t leg_cov[9] = { 0, 0, 4, 5, 5, 2, 3, 1, 6 };
                if (gs->eq_weapon_uid != 0) {
                    for (size_t i = 0; i < inv_lim; i++) {
                        if (gs->inv_uids[i] == gs->eq_weapon_uid) used_inv[i] = 1;
                    }
                }
                for (int e = 1; e < 9; e++) {
                    if (*slots[e].name != slots[e].buf || !slots[e].buf[0]) continue;
                    *slots[e].uid = 0;
                    int matched = 0;
                    for (size_t i = 0; i < inv_lim; i++) {
                        if (!used_inv[i] && gs->inv_uids[i] == 0 && hm->inv_items[i] &&
                            strcmp(hm->inv_items[i], slots[e].buf) == 0) {
                            *slots[e].name = hm->inv_items[i];
                            slots[e].buf[0] = '\0';
                            used_inv[i] = 1;
                            matched = 1;
                            break;
                        }
                    }
                    if (matched) continue;
                    for (size_t i = 0; i < inv_lim; i++) {
                        if (used_inv[i] || gs->inv_uids[i] == 0 || !hm->inv_items[i] ||
                            strcmp(hm->inv_items[i], slots[e].buf) != 0) continue;

                        arc_map_gameplay_fields gf = { 0 };
                        int32_t h = gs->invw ? arc_inv_find_uid(gs->invw, gs->inv_uids[i]) : 0;
                        int pro_ok = (h != 0 &&
                            game_resolve_gameplay_fields(gs,
                                arc_inv_pro_id(gs->invw, h), &gf) == ARC_FMT_OK);
                        if (pro_ok) {
                            uint32_t cov = (gf.item_inv_aid >> 14) & 7u;
                            if (gf.object_type != ARC_OBJ_TYPE_ARMOR ||
                                (e == 1 ? (cov >= 1u && cov <= 6u) : cov != leg_cov[e])) continue;
                        }

                        *slots[e].name = hm->inv_items[i];
                        *slots[e].uid = gs->inv_uids[i];
                        slots[e].buf[0] = '\0';
                        used_inv[i] = 1;
                        break;
                    }
                }
            }
#if ARCPORT_HAVE_SDL
            for (int e = 0; e < 9; e++) {
                if (*slots[e].uid && !game_inv_wield_uid_slot(gs, *slots[e].uid, e)) {
                    *slots[e].uid = 0;
                    *slots[e].name = NULL;
                    slots[e].buf[0] = '\0';
                }
            }
#endif
            int drp_trailer_ok = 0;
            if (eq9_trailer_ok && pre_has_drp && !r.err &&
                r.pos == pre_drp_start && pre_drp_end <= (size_t)r.len) {
                for (size_t i = 0; i < pre_drop_n && i < ARC_GAME_MAX_GROUND_DROPS; i++) {
                    gs->ground_drops[i] = pre_drops[i];
                }
                r.pos = pre_drp_end;
                drp_trailer_ok = 1;
                pre_drop_n = 0;
            }
            int dlgx_trailer_ok = 0;
            if (drp_trailer_ok && !r.err && r.pos + 8u <= (size_t)r.len) {
                uint32_t xmagic = sav_rd_u32(&r);
                uint32_t xcount = sav_rd_u32(&r);
                if (!r.err && xmagic == ARC_SESSION_DLGX_TRAILER_MAGIC &&
                    xcount <= ARC_GAME_DLG_LFLAG_EXT_MAX &&
                    r.pos + (size_t)xcount * 84u <= (size_t)r.len) {
                    for (uint32_t i = 0; i < xcount; i++) {
                        int32_t sid = sav_rd_i32(&r);
                        uint32_t xf[4];
                        int32_t xv[16];
                        for (int j = 0; j < 4; j++) xf[j] = sav_rd_u32(&r);
                        for (int j = 0; j < 16; j++) xv[j] = sav_rd_i32(&r);
                        if (r.err || sid <= 0 || find_npc_lslot(gs, sid) >= 0) continue;
                        int slot = alloc_npc_lslot(gs, sid);
                        uint32_t *dst_f = npc_lflags_ptr(gs, slot);
                        int32_t *dst_v = npc_lvars_ptr(gs, slot);
                        if (dst_f) memcpy(dst_f, xf, sizeof xf);
                        if (dst_v) memcpy(dst_v, xv, sizeof xv);
                    }
                    dlgx_trailer_ok = 1;
                }
            }
            if (dlgx_trailer_ok && !r.err && r.pos + 20u <= (size_t)r.len) {
                uint32_t cmagic = sav_rd_u32(&r);
                uint32_t wuid = sav_rd_u32(&r);
                int32_t whp = sav_rd_i32(&r);
                int32_t wmax = sav_rd_i32(&r);
                uint32_t cflags = sav_rd_u32(&r);
                if (!r.err && cmagic == ARC_SESSION_CMB2_TRAILER_MAGIC) {
                    if (wuid != 0u && wuid == gs->eq_weapon_uid && wmax > 0) {
                        gs->eq_weapon_hp_uid = wuid;
                        gs->eq_weapon_max_hp = wmax;
                        gs->eq_weapon_hp = (whp < 0) ? 0 : (whp > wmax ? wmax : whp);
                        game_weapon_save_hp(gs);
                    }
                    gs->p1_called_shot = (uint8_t)(cflags & 3u);
                    gs->p1_prowling = (uint8_t)((cflags >> 8) & 1u);
                    gs->virgil_joined = ((cflags >> 9) & 1u) ? 1 : 0;
                    gs->p1_always_run = (uint8_t)((cflags >> 10) & 1u);
                    saved_pc_unconscious = (uint8_t)((cflags >> 11) & 1u);
                    {
                        int ld = (int)((cflags >> 16) & 3u);
                        if (ld >= 0 && ld <= 2) {
                            gs->opt_difficulty = ld;
                            hm->opt_difficulty = ld;
                        }
                    }
                    gs->pc_poison_ticks = (uint8_t)((cflags >> 18) & 0xFu);
                    gs->pc_poison_accum_ms = 0u;
                    hm->pc_poisoned = (gs->pc_poison_ticks > 0u) ? 1 : 0;
                    gs->pc_bonus_hp_cp = (uint8_t)((cflags >> 22) & 0x1Fu);
                    gs->pc_bonus_ft_cp = (uint8_t)((cflags >> 27) & 0x1Fu);
                    if (r.pos + 4u <= (size_t)r.len) {
                        uint32_t mf_cnt = sav_rd_u32(&r);
                        if (!r.err && mf_cnt <= ARC_GAME_MAX_MOBS &&
                            (size_t)mf_cnt <= (size_t)r.len - r.pos) {
                            if (mf_cnt > 0u) {
                                saved_mob_flags = (uint8_t *)malloc((size_t)mf_cnt);
                            }
                            if (saved_mob_flags) {
                                saved_mob_flags_n = (size_t)mf_cnt;
                            }
                            sav_rd_bytes(&r, saved_mob_flags, (size_t)mf_cnt);
                            if (!r.err && r.pos + 12u <= r.len) {
                                arc_sav_rd curse = r;
                                if (sav_rd_u32(&curse) == ARC_SESSION_CURSE_TRAILER_MAGIC) {
                                    gs->curses_mask = sav_rd_u64(&curse);
                                    r = curse;
                                }
                            }
                            if (!r.err && r.pos + 4u <= r.len) {
                                arc_sav_rd mtef = r;
                                if (sav_rd_u32(&mtef) == ARC_SESSION_MTEF_TRAILER_MAGIC) {
                                    memset(gs->camp.mt_state.critters, 0,
                                           sizeof gs->camp.mt_state.critters);
                                    uint32_t crit_count = sav_rd_u32(&mtef);
                                    for (uint32_t i = 0; i < crit_count; i++) {
                                        uint32_t cid = sav_rd_u32(&mtef);
                                        int32_t fatigue = sav_rd_i32(&mtef);
                                        int32_t aptitude = sav_rd_i32(&mtef);
                                        int32_t resist = sav_rd_i32(&mtef);
                                        (void)arc_mt_critter_add(&gs->camp.mt_state, cid, fatigue, aptitude);
                                        arc_mt_critter_get(&gs->camp.mt_state, cid)->resist_threshold = resist;
                                    }
                                    uint32_t eff_count = sav_rd_u32(&mtef);
                                    for (uint32_t i = 0; i < eff_count; i++) {
                                        uint32_t cid = sav_rd_u32(&mtef);
                                        arc_mt_effect eff = {0};
                                        eff.effect_id = sav_rd_i32(&mtef);
                                        eff.spell_index = sav_rd_i32(&mtef);
                                        eff.caster_id = sav_rd_u32(&mtef);
                                        eff.duration_kind = sav_rd_i32(&mtef);
                                        eff.active = 1;
                                        (void)arc_mt_add_effect(&gs->camp.mt_state, cid, &eff);
                                    }
                                    if (!mtef.err && mtef.pos < mtef.len) {
                                        (void)sav_rd_u32(&mtef); /* Validated MTMN magic. */
                                        (void)game_read_mtmn_entries(&mtef, &gs->camp.mt_state);
                                    }
                                    if (!mtef.err && mtef.len - mtef.pos >= 8u &&
                                        sav_rd_u32(&mtef) == ARC_SESSION_MOBX_TRAILER_MAGIC) {
                                        uint32_t mc = sav_rd_u32(&mtef);
                                        if (!mtef.err && mc <= ARC_GAME_MAX_MOBS &&
                                            (size_t)mc * 70u <= mtef.len - mtef.pos) {
                                            if (mc > 0u) memset(saved_mobx, 0, (size_t)mc * sizeof *saved_mobx);
                                            if (mc <= ARC_GAME_MAX_MOBS) {
                                                has_saved_mobx = 1;
                                                saved_mobx_n = (size_t)mc;
                                                for (uint32_t i = 0; i < mc; i++) {
                                                    saved_mobx[i].tx = sav_rd_i32(&mtef);
                                                    saved_mobx[i].ty = sav_rd_i32(&mtef);
                                                    saved_mobx[i].art_id = sav_rd_u32(&mtef);
                                                    saved_mobx[i].orig_aid = sav_rd_u32(&mtef);
                                                    saved_mobx[i].object_flags = sav_rd_u32(&mtef);
                                                    saved_mobx[i].lock_flags = sav_rd_u32(&mtef);
                                                    saved_mobx[i].object_type = sav_rd_u32(&mtef);
                                                    saved_mobx[i].dialog_script_id = sav_rd_i32(&mtef);
                                                    saved_mobx[i].proto_num = sav_rd_i32(&mtef);
                                                    saved_mobx[i].has_object_id = sav_rd_u8(&mtef);
                                                    for (size_t j = 0; j < 24u; ++j)
                                                        saved_mobx[i].object_id_raw[j] = sav_rd_u8(&mtef);
                                                    saved_mobx[i].orig_tx = sav_rd_i32(&mtef);
                                                    saved_mobx[i].orig_ty = sav_rd_i32(&mtef);
                                                    saved_mobx[i].max_hp = (int8_t)sav_rd_u8(&mtef);
                                                }
                                                uint32_t wn = sav_rd_u32(&mtef);
                                                if (!mtef.err && wn <= 4096u) {
                                                    for (uint32_t k = 0; !mtef.err && k < wn; k++) {
                                                        uint32_t uid = sav_rd_u32(&mtef);
                                                        int32_t cur = sav_rd_i32(&mtef);
                                                        int32_t max = sav_rd_i32(&mtef);
                                                        int32_t wh = gs->invw ? arc_inv_find_uid(gs->invw, uid) : 0;
                                                        if (wh && max > 0) {
                                                            (void)arc_inv_set_durability(gs->invw, wh, cur, max);
                                                            if (cur <= 0)
                                                                (void)arc_inv_set_flags(gs->invw, wh,
                                                                    arc_inv_flags(gs->invw, wh) | ARC_IF_BROKEN);
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    if (!mtef.err) {
                                        mtef_restored = 1;
                                        r = mtef;
                                    } else {
                                        free(saved_mobx);
                                        saved_mobx = NULL;
                                        saved_mobx_n = 0;
                                        has_saved_mobx = 0;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    } else {
        hm->fate_pending = 0; /* ARC-21: no sidecar -> nothing pending */
        /* ARC-10: no valid sidecar -> same legacy rule as a sidecar without
         * the learned-schematic trailer: reset to the base-manual defaults
         * and mark the bootstrap done (never re-seeded later). The pack
         * view will be reset by game_apply_selected_character below, so
         * stale pre-existing instances and uid links must go too — they
         * could otherwise craft or unlink unrelated restored rows
         * (review r5 P2). */
        memset(gs->camp.mt_state.known_schematics, 0,
               sizeof gs->camp.mt_state.known_schematics);
        for (int i = 1; i <= GAME_SCHEMATIC_COUNT; i++) {
            (void)arc_mt_learn_schematic(&gs->camp.mt_state, i);
        }
        gs->mt_schem_seeded = 1;
        game_items_clear_pack_state(gs);
        original_save = 1; /* ARC-12: restore the original state below */
        if (ss.gsi.leader_portrait_id >= 0 && ss.gsi.leader_portrait_id < 12) {
            gs->char_idx = (int)ss.gsi.leader_portrait_id;
            gs->custom_mode = 0;
        }
        game_apply_selected_character(gs, &st->rms_vfs.rms, hm);
        if (ss.gsi.leader_name && ss.gsi.leader_name[0]) {
            snprintf(gs->pc_name_buf, sizeof gs->pc_name_buf, "%s", ss.gsi.leader_name);
            hm->pc_name = gs->pc_name_buf;
        }
        if (ss.gsi.display_name && ss.gsi.display_name[0]) {
            snprintf(gs->location_buf, sizeof gs->location_buf, "%s", ss.gsi.display_name);
            hm->location_name = gs->location_buf;
        }
        if (ss.gsi.leader_level > 0) {
            hm->pc_level = ss.gsi.leader_level;
            if (hm->pc_level > 1000000) hm->pc_level = 1000000;
            hm->pc_xp = (int32_t)arc_prog_xp_for_level(game_prog_rules_for(gs),
                                                       hm->pc_level);
            game_sync_progression_hud(gs, hm);
        }
        hm->day = ss.gsi.game_time_days > 0 ? ss.gsi.game_time_days : 1;
        int tm = ss.gsi.game_time_ms / 60000;
        if (tm >= 0) {
            hm->hour = (tm / 60) % 24;
            hm->minute = tm % 60;
        }
        gs->camp.vmstate.story_state = ss.gsi.story_state;
        /* ARC-23/ARC-33: the saved leader position may ONLY be adopted on a
         * POSITIVELY VERIFIED active-map match. The sole in-save party-
         * location carrier is the V2 character tail (fmt-save.md §6.3) whose
         * magic value is UNKNOWN (B-070), so arc_savestate_detect_active_map()
         * never reports a proven match: its pick is assumption-grade (a
         * V2-consistent tail or the sole committed map) and *confirmed stays
         * 0. The former numeric-window adoption — in-window tiles taken with
         * no map proof at all — is removed (ARC-33): an unproven, ambiguous
         * or proven-other-map detection keeps the scene start and says so
         * (fail-closed). Residue tails (truncation/undecodable bodies) never
         * even reach candidacy. */
        int gx = (int32_t)((uint64_t)ss.gsi.leader_loc & 0xFFFFFFFFu);
        int gy = (int32_t)((uint64_t)ss.gsi.leader_loc >> 32);
        char arc23_saved_map[128];
        int arc23_map_ambiguous = 0;
        int arc23_map_confirmed = 0;
        int arc23_other_map = 0;
        arc23_saved_map[0] = '\0';
        if (arc_savestate_detect_active_map(&ss, arc23_saved_map,
                                            sizeof arc23_saved_map,
                                            &arc23_map_ambiguous,
                                            &arc23_map_confirmed) ==
                ARC_SAVESTATE_OK &&
            arc23_map_confirmed && arc23_saved_map[0] &&
            !arc23_map_ambiguous) {
            if (game_map_dir_same(arc23_saved_map,
                                  "maps\\arcanum1-024-fixed")) {
                arc23_map_confirmed = 1; /* proven THIS scene: adopt below */
            } else {
                arc23_map_confirmed = 0;
                arc23_other_map = 1;     /* proven another map: block + say */
            }
        }
        int arc23_pos_kept = 0;
        if (gx > 0 && gy > 0 && !arc23_other_map && arc23_map_confirmed) {
            p1x = ctx = gx;
            p1y = cty = gy;
            p2x = gx - 1;
            p2y = gy - 1;
        } else if (gx > 0 && gy > 0) {
            arc23_pos_kept = 1; /* not provably this scene: keep start */
        }
        if (arc23_pos_kept) {
            snprintf(arc23_note + strlen(arc23_note),
                     sizeof arc23_note - strlen(arc23_note),
                     "%spos kept (%s)",
                     arc23_note[0] ? "; " : "",
                     arc23_other_map ? "other map" : "unverified");
        }
        if (arc23_map_ambiguous) {
            snprintf(arc23_note + strlen(arc23_note),
                     sizeof arc23_note - strlen(arc23_note),
                     "%smap ambiguous",
                     arc23_note[0] ? "; " : "");
        }
        skip_mob_active = (p1x >= 92500 && p1x <= 93500 && p1y >= 82000 && p1y <= 83200) ? 1 : 0;
    }

    uint32_t pc_id = (uint32_t)(gs->camp.cfg.p1_pc_handle > 0 ?
                                gs->camp.cfg.p1_pc_handle : 1);
    if (!mtef_restored) {
        (void)arc_mt_critter_add(&gs->camp.mt_state, pc_id,
                                 hm->fatigue, hm->pc_aptitude);
        if (gs->camp.cfg.p2_present) {
            uint32_t p2_id = (uint32_t)(gs->camp.cfg.p2_companion_handle > 0 ?
                                        gs->camp.cfg.p2_companion_handle : 2);
            if (p2_id != 0 && p2_id != pc_id) {
                (void)arc_mt_critter_add(&gs->camp.mt_state, p2_id, 0, 0);
            }
        }
    }
    const arc_mt_critter *pc = arc_mt_critter_get_const(&gs->camp.mt_state, pc_id);
    hm->maintained_spell_count = 0;
    memset(hm->maintained_spell_ids, 0, sizeof hm->maintained_spell_ids);
    if (pc) {
        for (int mi = 0; mi < ARC_MT_MAX_MAINTAINED; mi++) {
            if (!pc->maintained[mi].active) continue;
            size_t hi = (size_t)hm->maintained_spell_count++;
            if (hi < sizeof hm->maintained_spell_ids / sizeof hm->maintained_spell_ids[0]) {
                hm->maintained_spell_ids[hi] = pc->maintained[mi].spell_index;
            }
        }
    }

    game_teleport_and_sync_world(st, ctx, cty, p1x, p1y, p2x, p2y,
                                 p1_rot, p2_rot, skip_mob_active,
                                 has_saved_mobx ? NULL : saved_hp,
                                 has_saved_mobx ? NULL : saved_looted,
                                 saved_mob_count);
    gs->pc_unconscious = saved_pc_unconscious;
    hm->pc_unconscious = (int)saved_pc_unconscious;
    hm->show_follower_hud = (st->coop || gs->virgil_joined) ? 1 : 0;
    gs->p2_buf_dx = 0;
    gs->p2_buf_dy = 0;
    gs->p2_buf_ttl_ms = 0u;
    gs->p2_hp_regen_accum_ms = 0u;
    gs->p2_human_active = 0u;
    gs->p2_manual_ticks = 0u;
    if (gs->virgil_joined && !st->coop) {
        if (rms->scene.coop.p2 == ARC_COOP_SPECTATE) {
            rms->scene.draw_markers = 1;
            arc_coop_world cw = arc_scene_coop_world(&rms->scene);
            arc_coop_join(&rms->scene.coop, 0, p2x, p2y, &cw);
        }
        rms->scene.coop.p2x = p2x;
        rms->scene.coop.p2y = p2y;
    } else if (!gs->virgil_joined && !st->coop) {
        arc_coop_leave(&rms->scene.coop);
    }
    if (hm->show_follower_hud) {
        arc_combat *p2_cb = game_cb(gs);
        arc_combat_actor *p2 = p2_cb ? arc_combat_get_actor(p2_cb, GAME_CB_P2_ID) : NULL;
        if (p2) {
            p2->hp = hm->p2_hp > 0 ? hm->p2_hp : 0;
            p2->dead = hm->p2_hp <= 0;
        }
    }
    if (hm->show_follower_hud && hm->p2_hp <= 0) {
        game_trigger_player_oneshot(st, 2u, ARC_ANIM_DEATH, 1u);
    } else if (gs->p2_oneshot_anim == ARC_ANIM_DEATH) {
        gs->p2_oneshot_anim = 0u;
        gs->p2_oneshot_hold = 0u;
        gs->p2_anim_ms = 0u;
        rms->p2_anim = ARC_ANIM_IDLE;
        rms->p2_frame = 0u;
    }
    /* ARC-12/ARC-23: original slots (no arcport_session.sav sidecar)
     * additionally restore the saved dynamic instances of the loaded map
     * and REPORT every save part the port cannot verifiably apply (counts
     * only — never a payload or map name): skipped malformed records,
     * unverified static diffs (SV-MD), verbatim TimeEvent/Anim payloads
     * (SV-ANIM/SV-TIMEEVENT), and the opaque party runtime state incl. PC
     * inventories (SV-MDY) which keeps the documented fresh baseline.
     * Quest/story flags were already bridged while reading the slot
     * (data2.sav -> quest store, GSI story -> vmstate). */
    char arc12_note[152] = { 0 };
    if (arc23_note[0]) {
        snprintf(arc12_note, sizeof arc12_note, " | %s", arc23_note);
    }
    size_t md_applied = 0, md_unmatched = 0, md_skipped = 0;
    size_t arc12_malformed = 0;
    arc_savestate_restore_plan arc23_plan;
    memset(&arc23_plan, 0, sizeof arc23_plan);
    int arc12_restored = 0;
    size_t static_mob_n = st->rms_vfs.mob_count < ARC_GAME_MAX_MOBS ? st->rms_vfs.mob_count : ARC_GAME_MAX_MOBS;
    size_t mobx_map[ARC_GAME_MAX_MOBS];
    for (size_t k = 0; k < ARC_GAME_MAX_MOBS; ++k) mobx_map[k] = SIZE_MAX;
    uint8_t mobx_matched[ARC_GAME_MAX_MOBS];
    memset(mobx_matched, 0, sizeof mobx_matched);
    uint8_t static_locked[ARC_GAME_MAX_MOBS];
    for (size_t mi = 0; mi < static_mob_n; mi++) static_locked[mi] = (st->rms_vfs.mob_meta[mi].lock_flags & 1u) ? 1u : 0u;
    if (original_save || gs->has_orig_save_base) {
        arc12_restored = game_restore_original_state(st, &ss, &arc12_malformed,
                                                     &md_applied, &md_unmatched, &md_skipped,
                                                     &arc23_plan);
    }
    if (!original_save) {
            for (size_t k = 0; has_saved_mobx && k < saved_mobx_n; ++k) {
                size_t mi = 0;
                if (saved_mobx[k].has_object_id) {
                    int16_t saved_oid_type = (int16_t)((uint16_t)saved_mobx[k].object_id_raw[0] |
                        ((uint16_t)saved_mobx[k].object_id_raw[1] << 8));
                    for (; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; ++mi) {
                        if (mobx_matched[mi]) continue;
                        arc_map_mob_meta *candidate = &st->rms_vfs.mob_meta[mi];
                        if (candidate->has_object_id &&
                            candidate->object_id.oid_type == saved_oid_type &&
                            memcmp(candidate->object_id.raw + 8, saved_mobx[k].object_id_raw + 8, 16) == 0)
                            break;
                    }
                    if (mi >= st->rms_vfs.mob_count || mi >= ARC_GAME_MAX_MOBS)
                        mi = SIZE_MAX;
                } else {
                    mi = SIZE_MAX;
                    size_t live_mob_n = st->rms_vfs.mob_count < ARC_GAME_MAX_MOBS
                        ? st->rms_vfs.mob_count : ARC_GAME_MAX_MOBS;
                    for (size_t pass = 0; pass < 3u && mi == SIZE_MAX; ++pass) {
                        size_t first = pass == 0u ? k : pass == 1u ? 0u : static_mob_n;
                        size_t limit = pass == 0u ? (k < live_mob_n ? k + 1u : 0u) :
                            pass == 1u ? static_mob_n : live_mob_n;
                        for (size_t cand = first; cand < limit; ++cand) {
                            arc_map_mob_meta *candidate = &st->rms_vfs.mob_meta[cand];
                            if (!mobx_matched[cand] && !candidate->has_object_id &&
                                candidate->proto_num == saved_mobx[k].proto_num &&
                                candidate->object_type == saved_mobx[k].object_type &&
                                gs->mob_orig_tx[cand] == saved_mobx[k].orig_tx &&
                                gs->mob_orig_ty[cand] == saved_mobx[k].orig_ty) {
                                mi = cand;
                                break;
                            }
                        }
                    }
                }
                if (mi != SIZE_MAX) {
                    mobx_map[k] = mi;
                    mobx_matched[mi] = 1;
                }
            }
            if (has_saved_mobx) {
                size_t remap[ARC_GAME_MAX_MOBS];
                for (size_t mi = 0; mi < static_mob_n; ++mi) remap[mi] = mi;
                size_t out_n = static_mob_n;
                for (size_t mi = static_mob_n; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; ++mi) {
                    if (!mobx_matched[mi]) {
                        remap[mi] = SIZE_MAX;
                        continue;
                    }
                    if (out_n != mi) {
                        st->rms_vfs.mob_meta[out_n] = st->rms_vfs.mob_meta[mi];
                        st->rms_vfs.mob_objs[out_n] = st->rms_vfs.mob_objs[mi];
                        gs->mob_orig_aid[out_n] = gs->mob_orig_aid[mi];
                        gs->mob_orig_tx[out_n] = gs->mob_orig_tx[mi];
                        gs->mob_orig_ty[out_n] = gs->mob_orig_ty[mi];
                        gs->mob_dyn[out_n] = gs->mob_dyn[mi];
                        gs->mob_ai_id[out_n] = arc_campaign_mob_ai_id((uint32_t)out_n);
                        gs->mob_hp[out_n] = gs->mob_hp[mi];
                        gs->mob_max_hp[out_n] = gs->mob_max_hp[mi];
                    }
                    remap[mi] = out_n++;
                }
                st->rms_vfs.mob_count = out_n;
                for (size_t k = 0; k < saved_mobx_n && k < ARC_GAME_MAX_MOBS; ++k)
                    if (mobx_map[k] != SIZE_MAX) mobx_map[k] = remap[mobx_map[k]];
            }
            for (size_t k = 0; has_saved_mobx && k < saved_mobx_n; ++k) {
                size_t mi = mobx_map[k];
                if (mi == SIZE_MAX) {
                    int idx = arc_real_map_vfs_scene_spawn_mob(&st->rms_vfs,
                        saved_mobx[k].art_id, saved_mobx[k].tx, saved_mobx[k].ty,
                        saved_mobx[k].object_type, saved_mobx[k].object_flags,
                        saved_mobx[k].proto_num);
                    if (idx < 0 || (size_t)idx >= ARC_GAME_MAX_MOBS) continue;
                    mi = (size_t)idx;
                    arc_map_mob_meta *spawned = &st->rms_vfs.mob_meta[mi];
                    arc_map_gameplay_fields gp;
                    memset(&gp, 0, sizeof gp);
                    if (game_resolve_gameplay_fields(gs, saved_mobx[k].proto_num, &gp) == ARC_FMT_OK) {
                        spawned->inven_source = gp.inven_source;
                        spawned->retail_price_mult = gp.retail_price_mult;
                        if (gp.description_id > 0) spawned->name_id = gp.description_id;
                        spawned->lock_difficulty = gp.lock_difficulty;
                        spawned->key_id = gp.key_id;
                        spawned->reaction_base = gp.reaction_base;
                    }
                    gs->mob_max_hp[mi] = 0;
                    spawned->has_object_id = saved_mobx[k].has_object_id;
                    if (spawned->has_object_id) {
                        memcpy(spawned->object_id.raw, saved_mobx[k].object_id_raw, 24);
                        spawned->object_id.oid_type = (int16_t)((uint16_t)saved_mobx[k].object_id_raw[0] |
                            ((uint16_t)saved_mobx[k].object_id_raw[1] << 8));
                        spawned->has_object_id = (uint8_t)oid_is_nonnull(&spawned->object_id);
                    }
                    gs->mob_ai_id[mi] = arc_campaign_mob_ai_id((uint32_t)mi);
                    gs->mob_dyn[mi] = 1u;
                    mobx_map[k] = mi;
                    mobx_matched[mi] = 1;
                }
                gs->mob_orig_tx[mi] = saved_mobx[k].orig_tx;
                gs->mob_orig_ty[mi] = saved_mobx[k].orig_ty;
                arc_scene_obj *o = &st->rms_vfs.mob_objs[mi];
                arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
                m->tx = o->tx = saved_mobx[k].tx;
                m->ty = o->ty = saved_mobx[k].ty;
                gs->mob_orig_aid[mi] = saved_mobx[k].orig_aid ? saved_mobx[k].orig_aid : saved_mobx[k].art_id;
                gs->mob_max_hp[mi] = saved_mobx[k].max_hp;
                m->art_id = o->art_id = saved_mobx[k].art_id;
                m->object_flags = saved_mobx[k].object_flags;
                m->lock_flags = saved_mobx[k].lock_flags;
                m->dialog_script_id = saved_mobx[k].dialog_script_id;
                o->object_flags = saved_mobx[k].object_flags |
                                  (o->object_flags & ARC_SCENE_OBJ_FLAG_BLEND_ADD);
            }
            if (has_saved_mobx) {
                for (size_t k = 0; k < saved_mobx_n && k < ARC_GAME_MAX_MOBS; ++k) {
                    size_t mi = mobx_map[k];
                    if (mi == SIZE_MAX || !saved_hp || k >= saved_mob_count) continue;
                    gs->mob_hp[mi] = saved_hp[k];
                    if (gs->mob_hp[mi] <= 0 && (st->rms_vfs.mob_meta[mi].object_type == ARC_OBJ_TYPE_NPC || st->rms_vfs.mob_meta[mi].object_type == ARC_OBJ_TYPE_PC)) set_mob_corpse_art(&st->rms_vfs, mi);
                }
            } else {
                size_t hp_lim = saved_hp && saved_mob_count < st->rms_vfs.mob_count
                                    ? saved_mob_count : st->rms_vfs.mob_count;
                if (!saved_hp) hp_lim = 0;
                if (hp_lim > ARC_GAME_MAX_MOBS) hp_lim = ARC_GAME_MAX_MOBS;
                for (size_t mi = 0; mi < hp_lim; mi++) {
                    gs->mob_hp[mi] = saved_hp[mi];
                    if (gs->mob_hp[mi] <= 0 && (st->rms_vfs.mob_meta[mi].object_type == ARC_OBJ_TYPE_NPC || st->rms_vfs.mob_meta[mi].object_type == ARC_OBJ_TYPE_PC)) set_mob_corpse_art(&st->rms_vfs, mi);
                    else if (gs->mob_hp[mi] > 0 && gs->mob_orig_aid[mi])
                        st->rms_vfs.mob_meta[mi].art_id = st->rms_vfs.mob_objs[mi].art_id = gs->mob_orig_aid[mi];
                }
            }
            if (skip_mob_active) sync_crash_passenger_corpses(gs, &st->rms_vfs);
            size_t lim = has_saved_mobx ? saved_mobx_n : st->rms_vfs.mob_count;
            if (lim > ARC_GAME_MAX_MOBS) lim = ARC_GAME_MAX_MOBS;
            for (size_t k = 0; k < lim; k++) {
                size_t mi = has_saved_mobx ? mobx_map[k] : k;
                if (mi == SIZE_MAX || mi >= st->rms_vfs.mob_count || mi >= ARC_GAME_MAX_MOBS) continue;
                if (saved_looted && k < saved_mob_count)
                    gs->mob_looted[mi] = saved_looted[k];
                if (!saved_mob_flags || k >= saved_mob_flags_n) continue;
                uint8_t mf = saved_mob_flags[k];
                if (has_saved_mobx) st->rms_vfs.mob_meta[mi].lock_flags = saved_mobx[k].lock_flags;
                gs->mob_unlocked[mi]      = (mf & 1u) ? 1u : 0u;
                gs->mob_pickpocketed[mi]  = (mf & 2u) ? 1u : 0u;
                gs->mob_trap_spotted[mi]  = (mf & 4u) ? 1u : 0u;
                gs->mob_trap_disarmed[mi] = (mf & 8u) ? 1u : 0u;
                if (mf & 0x20u) {
                    if (mf & 0x10u) st->rms_vfs.mob_meta[mi].lock_flags |= 1u;
                    else st->rms_vfs.mob_meta[mi].lock_flags &= ~1u;
                } else if (gs->mob_unlocked[mi]) { st->rms_vfs.mob_meta[mi].lock_flags &= ~1u; }
                else if (mi < static_mob_n && static_locked[mi]) { st->rms_vfs.mob_meta[mi].lock_flags |= 1u; }
                if (mf & 0x80u) {
                    if (st->rms_vfs.mob_meta[mi].object_type == ARC_OBJ_TYPE_PORTAL) {
                        if (mf & 0x40u) {
                            st->rms_vfs.mob_meta[mi].object_flags |= ARC_OBJ_FLAG_NO_BLOCK;
                            st->rms_vfs.mob_objs[mi].object_flags |= ARC_OBJ_FLAG_NO_BLOCK;
                        } else {
                            st->rms_vfs.mob_meta[mi].object_flags &= ~ARC_OBJ_FLAG_NO_BLOCK;
                            st->rms_vfs.mob_objs[mi].object_flags &= ~ARC_OBJ_FLAG_NO_BLOCK;
                        }
                    } else if (st->rms_vfs.mob_meta[mi].object_type == ARC_OBJ_TYPE_CONTAINER) {
                        if (mf & 0x40u) st->rms_vfs.mob_meta[mi].lock_flags |= 2u;
                        else st->rms_vfs.mob_meta[mi].lock_flags &= ~2u;
                    }
                }
            }
    }
    free(saved_hp);
    saved_hp = NULL;
    free(saved_looted);
    saved_looted = NULL;
    free(saved_mob_flags);
    saved_mob_flags = NULL;
    free(saved_mobx);
    saved_mobx = NULL;
    if (original_save || gs->has_orig_save_base) {
        if (original_save) {
        if (md_applied || md_unmatched || md_skipped) {
            snprintf(arc12_note + strlen(arc12_note), sizeof arc12_note - strlen(arc12_note),
                     "%smd applied=%lu unmatched=%lu skipped=%lu", arc12_note[0] ? "; " : " | ",
                     (unsigned long)md_applied, (unsigned long)md_unmatched, (unsigned long)md_skipped);
        }
        if (arc12_restored > 0 || arc12_malformed > 0) {
            snprintf(arc12_note + strlen(arc12_note),
                     sizeof arc12_note - strlen(arc12_note),
                     "%s%d inst, %lu bad",
                     arc12_note[0] ? "; " : "", arc12_restored,
                     (unsigned long)arc12_malformed);
        }
        /* ARC-23 fail-closed summary: ONE bounded line for everything the
         * port cannot verifiably apply (fmt-save.md spikes SV-MD / SV-ANIM
         * / SV-TIMEEVENT / SV-MDY). The worst case of ALL notes — position
         * fallback, ambiguity, max-width counters, summary — is ~110 bytes
         * and fits the 152-B buffer (and through it the 256-B status line)
         * by construction, so no report is ever swallowed by truncation. */
        if (arc23_plan.md_records > 0 || arc23_plan.has_timeevent ||
            arc23_plan.has_anim || arc23_plan.mdy_tail_bytes > 0) {
            snprintf(arc12_note + strlen(arc12_note),
                     sizeof arc12_note - strlen(arc12_note),
                     "; gated md=%lu te/a=%d/%d p=%d",
                     (unsigned long)arc23_plan.md_records,
                     arc23_plan.has_timeevent ? 1 : 0,
                     arc23_plan.has_anim ? 1 : 0,
                     arc23_plan.mdy_tail_bytes > 0 ? 1 : 0);
        }
        }
    }
    free(saved_hp);
    free(saved_looted);
    free(saved_mob_flags);
    free(saved_mobx);

    /* ARC-20 (r11): equipment identity is only as good as its PROOF —
     * re-validate at the COMMON tail (every load path passes here): a uid
     * that no longer resolves to a live pack WEAPON instance (invalid
     * sidecar header that skipped the reader-tail clear, cleared pack) or
     * a display without a proven uid (legacy starting gear restored by
     * game_apply_selected_character) is cleared. The strictly-validated
     * rebind from the sidecar reader tail survives this check. */
    if (gs->eq_weapon_uid != 0) {
        int32_t eh = gs->invw ? arc_inv_find_uid(gs->invw, gs->eq_weapon_uid) : 0;
        arc_map_gameplay_fields egf;
        memset(&egf, 0, sizeof egf);
        if (eh == 0 ||
            game_resolve_gameplay_fields(gs,
                    arc_inv_pro_id(gs->invw, eh), &egf) != ARC_FMT_OK ||
            egf.object_type != ARC_OBJ_TYPE_WEAPON) {
            gs->eq_weapon_uid = 0;
        }
    }
    if (gs->eq_weapon_uid == 0 && hm->eq_weapon) {
        hm->eq_weapon = NULL;
        gs->eq_weapon_buf[0] = '\0';
    }

    hm->pc_alignment = gs->pc_alignment;
    hm->world_map_discovered_mask = gs->world_map_discovered_mask;
    game_inv_cursor_sync_visible(&st->hud, hm);
    game_sync_hud_quests(gs, hm);
    gs->screen = ARC_GAME_INGAME;
    gs->load_from_ingame = 0;
    gs->save_menu_mode = 0;
    snprintf(gs->status_buf, sizeof gs->status_buf,
             "Loaded campaign from Slot %d (%s)%s",
             slot_idx + 1, hm->location_name ? hm->location_name : "Arcanum",
             arc12_note);
    hm->status_line = gs->status_buf;
    if (pre_drop_n > 0) game_free_prestaged_drops(gs, pre_drops, pre_drop_n);
    game_inv_stage_free(&pre_inv);
    arc_savestate_free(&ss);
    return 0;
}
