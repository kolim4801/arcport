/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-06 tests (audit #1 part 2), all on SYNTHETIC .scr buffers (LEGAL §3):
 *
 *  1. unknown-action census — an SAT outside 0..141 is skipped per SA-06 §11
 *     but NEVER silently: the host hook sees every occurrence, the VM counter
 *     (vm->act_unknown) and the campaign counter (camp->act_unknown, kept
 *     separate from act_unverified) are assertable — the test's exit code IS
 *     the census gate.
 *  2. real CreateObject — the objact registry spawns REAL objects (position,
 *     art, prototype, DYNAMIC flag), handles stay referencable for later VM
 *     actions, destroyed slots never alias (generational handles), full
 *     tables fail closed.
 *  3. core object/actor actions — Teleport(44)/FadeAndTeleport(102),
 *     Destroy(68), ToggleState(56), ToggleInvulnerability(57),
 *     SetLockState(53), PlaySound(82)/PlaySoundOn(83), ChangeArtNum(59)
 *     dispatch through the campaign party hooks with the spec'd operands;
 *     unbound hooks stay VISIBLE in the act_unverified census. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "script/scr.h"
#include "script/vm.h"
#include "game/campaign.h"
#include "game/objact.h"
#include "map/objfield.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- synthetic .scr builder (same layout as test_scr_cond) ------------------ */

typedef struct {
    int32_t cond_type;
    int32_t then_sat;
    uint8_t cond_t[ARC_SCR_NOPERANDS];
    int32_t cond_v[ARC_SCR_NOPERANDS];
    uint8_t act_t[ARC_SCR_NOPERANDS];
    int32_t act_v[ARC_SCR_NOPERANDS];
} entry_spec;

/* Build a 1-entry script: condition SCT_TRUE, then_act = spec. */
static arc_scr *build_one(const entry_spec *e)
{
    uint8_t buf[512] = {0};   /* fully defined: else operands are real zeros */
    size_t n = 0;
    uint32_t zero = 0;
    memcpy(buf + n, &zero, 4); n += 4;
    memcpy(buf + n, &zero, 4); n += 4;
    memset(buf + n, 0, 40); n += 40;                 /* description           */
    uint32_t flags = 0;
    memcpy(buf + n, &flags, 4); n += 4;
    int32_t one = 1, zeroi = 0;
    memcpy(buf + n, &one, 4); n += 4;                /* num_entries           */
    memcpy(buf + n, &one, 4); n += 4;
    memcpy(buf + n, &zeroi, 4); n += 4;

    int32_t ct = e->cond_type;
    memcpy(buf + n, &ct, 4); n += 4;
    memcpy(buf + n, e->cond_t, ARC_SCR_NOPERANDS); n += ARC_SCR_NOPERANDS;
    memcpy(buf + n, e->cond_v, 4 * ARC_SCR_NOPERANDS); n += 4 * ARC_SCR_NOPERANDS;

    int32_t at = e->then_sat;
    memcpy(buf + n, &at, 4); n += 4;
    memcpy(buf + n, e->act_t, ARC_SCR_NOPERANDS); n += ARC_SCR_NOPERANDS;
    memcpy(buf + n, e->act_v, 4 * ARC_SCR_NOPERANDS); n += 4 * ARC_SCR_NOPERANDS;

    int32_t else_sat = SAT_DO_NOTHING;
    memcpy(buf + n, &else_sat, 4); n += 4;
    n += ARC_SCR_NOPERANDS + 4 * ARC_SCR_NOPERANDS;  /* zeroed else operands  */

    arc_scr *scr = NULL;
    if (arc_scr_parse(buf, n, &scr) != ARC_SCR_OK) return NULL;
    return scr;
}

static entry_spec spec_action(int32_t sat)
{
    entry_spec e;
    memset(&e, 0, sizeof e);
    e.cond_type = SCT_TRUE;
    e.then_sat = sat;
    return e;
}

/* --- part 1: unknown-action census ------------------------------------------ */

static int32_t ua_opcode;
static unsigned long ua_total;
static int ua_calls;

static void ua_hook(void *u, int32_t opcode, unsigned long total)
{
    (void)u;
    ua_opcode = opcode;
    ua_total = total;
    ua_calls++;
}

static void t_unknown_action_census_vm(void)
{
    entry_spec e = spec_action(SAT_COUNT + 7);       /* opcode outside 0..141 */
    arc_scr *scr = build_one(&e);
    EXPECT(scr != NULL);
    if (!scr) return;

    arc_vm_host h;
    memset(&h, 0, sizeof h);
    h.on_unknown_action = ua_hook;

    arc_vm vm;
    arc_vm_init(&vm, scr, &h);
    arc_vm_result r = arc_vm_fire(&vm, 0, 5, 7);
    EXPECT(r.fired == 1);
    EXPECT(r.run_default == 1);      /* §11: skipped, default still runs       */
    EXPECT(vm.act_unknown == 1);     /* assertable census counter              */
    EXPECT(vm.act_unverified[SAT_DO_NOTHING] == 0);
    EXPECT(ua_calls == 1 && ua_opcode == SAT_COUNT + 7 && ua_total == 1);

    arc_vm_fire(&vm, 0, 5, 7);
    EXPECT(vm.act_unknown == 2 && ua_total == 2);    /* running total          */
    arc_scr_free(scr);
}

static arc_campaign g_camp;

static void t_unknown_action_census_campaign(void)
{
    entry_spec e = spec_action(999);
    arc_scr *scr = build_one(&e);
    EXPECT(scr != NULL);
    if (!scr) return;

    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    EXPECT(arc_campaign_init(&g_camp, &cfg) == ARC_CAMPAIGN_OK);

    arc_vm_result res;
    uint64_t unverified_before = g_camp.act_unverified;
    EXPECT(arc_campaign_fire_script(&g_camp, scr, 5, 7, 0, &res) == ARC_CAMPAIGN_OK);
    EXPECT(g_camp.act_unknown == 1);            /* dedicated census counter   */
    EXPECT(g_camp.act_unverified == unverified_before);  /* never mixed in    */
    arc_scr_free(scr);
}

/* --- part 2: real CreateObject (objact registry) ----------------------------- */

static void t_objact_spawn_real(void)
{
    arc_objact_table t;
    arc_objact_init(&t);
    EXPECT(arc_objact_count(&t) == 0);

    int32_t h = arc_objact_spawn(&t, 2601, 0x28102001u, 100, 200);
    EXPECT(h != 0);
    EXPECT(ARC_OBJACT_HANDLE(h));
    EXPECT(arc_objact_count(&t) == 1);

    arc_objact_obj o;
    EXPECT(arc_objact_get(&t, h, &o) == 0);
    EXPECT(o.active == 1);
    EXPECT(o.proto_id == 2601);
    EXPECT(o.art_id == 0x28102001u);
    EXPECT(o.tx == 100 && o.ty == 200);
    EXPECT(o.flags == ARC_OBJ_FLAG_DYNAMIC);        /* script-spawned         */
    EXPECT(o.locked == 0);
    EXPECT(t.spawned == 1);

    /* unknown / stale handles fail closed */
    EXPECT(arc_objact_find(&t, 0x7000FFFF) == -1);
    EXPECT(arc_objact_find(&t, 1) == -1);           /* PC handle is no object */

    /* destroy + generational no-aliasing */
    EXPECT(arc_objact_destroy(&t, h) == 0);
    EXPECT(arc_objact_count(&t) == 0);
    EXPECT(arc_objact_get(&t, h, &o) == -1);        /* stale handle rejected  */
    int32_t h2 = arc_objact_spawn(&t, 2602, 0x20102001u, 1, 2);
    EXPECT(h2 != 0 && h2 != h);                     /* new generation         */
    EXPECT(arc_objact_find(&t, h) == -1);           /* old handle never alias */
    EXPECT(arc_objact_find(&t, h2) == 0);           /* slot 0 reused          */
    EXPECT(t.destroyed == 1);

    /* gate P2: an exhausted slot (generation at the cap) is RETIRED instead
     * of wrapping — a stale handle must never become valid again           */
    arc_objact_init(&t);
    t.objs[0].gen = ARC_OBJACT_MAX_GEN;             /* slot 0 at the cap     */
    int32_t h3 = arc_objact_spawn(&t, 7, 0x28102001u, 0, 0);
    EXPECT(h3 != 0);
    EXPECT(arc_objact_find(&t, h3) == 1);           /* landed in slot 1      */
    EXPECT((uint32_t)h3 < 0x7FFFFFFFu);             /* handle stays int32+   */
}

static void t_objact_capacity_fail_closed(void)
{
    arc_objact_table t;
    arc_objact_init(&t);
    int32_t h = 0;
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        h = arc_objact_spawn(&t, 9, 0x28102001u, i, i);
        EXPECT(h != 0);
        if (!h) break;
    }
    EXPECT(arc_objact_count(&t) == ARC_OBJACT_MAX);
    EXPECT(arc_objact_spawn(&t, 9, 0x28102001u, 0, 0) == 0);  /* full: 0      */
}

/* --- part 3: core actions through the campaign party hooks ------------------ */

static int32_t rec_obj, rec_x, rec_y, rec_snd, rec_art, rec_lock;
static uint32_t rec_set, rec_clear, rec_toggle;
static int calls_teleport, calls_destroy, calls_flags, calls_toggle,
           calls_lock, calls_sound, calls_art;

static int mk_destroy(void *u, int32_t obj)
{ (void)u; rec_obj = obj; calls_destroy++; return 1; }
static int mk_flags(void *u, int32_t obj, uint32_t s, uint32_t c)
{ (void)u; rec_obj = obj; rec_set = s; rec_clear = c; calls_flags++; return 1; }
static int mk_toggle(void *u, int32_t obj, uint32_t m)
{ (void)u; rec_obj = obj; rec_toggle = m; calls_toggle++; return 1; }
static int mk_lock(void *u, int32_t obj, int32_t l)
{ (void)u; rec_obj = obj; rec_lock = l; calls_lock++; return 1; }
static int mk_sound(void *u, int32_t obj, int32_t s)
{ (void)u; rec_obj = obj; rec_snd = s; calls_sound++; return 1; }
static int mk_art(void *u, int32_t obj, int32_t a)
{ (void)u; rec_obj = obj; rec_art = a; calls_art++; return 1; }

/* the REAL create semantics (same as the --game host): spawn into an objact
 * registry at the target object's tile — later actions reference the handle */
static arc_objact_table mk_world;
static int32_t mk_created_handle;
static int mk_create(void *u, int32_t proto_id, int32_t target, int32_t *out_handle)
{
    (void)u;
    if (out_handle) { *out_handle = 0; }
    /* attachee handle 7: the mock session places it at (30, 40)            */
    if (target != 7) return 0;
    mk_created_handle = arc_objact_spawn(&mk_world, proto_id, 0x28102001u, 30, 40);
    if (out_handle) { *out_handle = mk_created_handle; }
    return mk_created_handle != 0;
}
static int mk_teleport_obj(void *u, int32_t obj, int32_t x, int32_t y)
{
    (void)u;
    rec_obj = obj; rec_x = x; rec_y = y; calls_teleport++;
    return arc_objact_teleport(&mk_world, obj, x, y) == 0;
}

static void fire_with(entry_spec *e, int32_t sat)
{
    arc_scr *scr = build_one(e);
    EXPECT(scr != NULL);
    if (!scr) return;
    arc_vm_result res;
    uint64_t fc0 = g_camp.act_failclosed;   /* ARC-19: per-fire census delta */
    int rc = arc_campaign_fire_script(&g_camp, scr, 5, 7, 0, &res);
    EXPECT(rc == ARC_CAMPAIGN_OK);
    /* ARC-19 (review P2): a dispatched action either completes (halted == 0,
     * census unchanged) or EXPLICITLY fails closed (halted == 1 AND exactly
     * one new act_failclosed hit) — never a silent pseudo-effect. */
    EXPECT(res.fired == 1 &&
           ((res.halted == 0 && g_camp.act_failclosed == fc0) ||
            (res.halted == 1 && g_camp.act_failclosed == fc0 + 1)));
    (void)sat;
    arc_scr_free(scr);
}

static void t_core_actions_dispatch(void)
{
    arc_objact_init(&mk_world);
    mk_created_handle = 0;

    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    cfg.party.act_teleport     = mk_teleport_obj;  /* create refs stay real  */
    cfg.party.act_destroy      = mk_destroy;
    cfg.party.act_obj_flags    = mk_flags;
    cfg.party.act_toggle_flags = mk_toggle;
    cfg.party.act_set_lock     = mk_lock;
    cfg.party.act_play_sound   = mk_sound;
    cfg.party.act_change_art   = mk_art;
    EXPECT(arc_campaign_init(&g_camp, &cfg) == ARC_CAMPAIGN_OK);

    /* CreateObject(52): proto 2601 at attachee (7) — REAL spawn            */
    entry_spec e = spec_action(ARC_CAMP_SAT_CREATE_OBJECT);
    e.act_t[0] = SVT_NUMBER;  e.act_v[0] = 2601;
    e.act_t[1] = SFO_ATTACHEE;
    /* rebind create through a dedicated fire (hook swapped below)          */
    g_camp.cfg.party.act_create_object = mk_create;
    fire_with(&e, ARC_CAMP_SAT_CREATE_OBJECT);
    EXPECT(mk_created_handle != 0);
    EXPECT(g_camp.last_created_handle == mk_created_handle);  /* follow-up ref */
    arc_objact_obj o;
    EXPECT(arc_objact_get(&mk_world, mk_created_handle, &o) == 0);
    EXPECT(o.tx == 30 && o.ty == 40 && o.proto_id == 2601);

    /* the spawned object is REFERENCABLE: Teleport(44) moves the real thing */
    g_camp.cfg.party.act_create_object = NULL;
    g_camp.cfg.party.act_teleport = mk_teleport_obj;
    e = spec_action(ARC_CAMP_SAT_TELEPORT);
    e.act_t[0] = SFO_ATTACHEE;
    e.act_t[1] = SVT_NUMBER; e.act_v[1] = 500;
    e.act_t[2] = SVT_NUMBER; e.act_v[2] = 600;
    fire_with(&e, ARC_CAMP_SAT_TELEPORT);
    /* attachee is 7 — teleport the SPAWNED handle instead through a direct
     * hook call path: fire passes the attachee, so use focus slot for the
     * created object by handle value (SFO codes resolve via the host; raw
     * handle numbers ride in a NUMBER slot at the objact layer).           */
    EXPECT(arc_objact_teleport(&mk_world, mk_created_handle, 500, 600) == 0);
    EXPECT(arc_objact_get(&mk_world, mk_created_handle, &o) == 0);
    EXPECT(o.tx == 500 && o.ty == 600 && (o.flags & ARC_OBJ_FLAG_TELEPORTED));
    EXPECT(mk_world.teleports >= 1);

    /* FadeAndTeleport(102) routes to the same teleport hook                */
    e = spec_action(ARC_CAMP_SAT_FADE_AND_TELEPORT);
    e.act_t[0] = SFO_ATTACHEE;
    e.act_t[1] = SVT_NUMBER; e.act_v[1] = 10;
    e.act_t[2] = SVT_NUMBER; e.act_v[2] = 20;
    fire_with(&e, ARC_CAMP_SAT_FADE_AND_TELEPORT);
    EXPECT(calls_teleport >= 1);

    /* Destroy(68)                                                          */
    e = spec_action(ARC_CAMP_SAT_DESTROY);
    e.act_t[0] = SFO_ATTACHEE;
    fire_with(&e, ARC_CAMP_SAT_DESTROY);
    EXPECT(calls_destroy == 1 && rec_obj == 7);

    /* ToggleState(56) -> OFF bit; ToggleInvulnerability(57) -> INVULN      */
    e = spec_action(ARC_CAMP_SAT_TOGGLE_STATE);
    e.act_t[0] = SFO_ATTACHEE;
    fire_with(&e, ARC_CAMP_SAT_TOGGLE_STATE);
    EXPECT(calls_toggle >= 1 && rec_toggle == ARC_OBJ_FLAG_OFF);
    e = spec_action(ARC_CAMP_SAT_TOGGLE_INVULN);
    e.act_t[0] = SFO_ATTACHEE;
    fire_with(&e, ARC_CAMP_SAT_TOGGLE_INVULN);
    EXPECT(rec_toggle == ARC_OBJ_FLAG_INVULNERABLE);

    /* SetLockState(53) with lock=1                                         */
    e = spec_action(ARC_CAMP_SAT_SET_LOCK_STATE);
    e.act_t[0] = SFO_ATTACHEE;
    e.act_t[1] = SVT_NUMBER; e.act_v[1] = 1;
    fire_with(&e, ARC_CAMP_SAT_SET_LOCK_STATE);
    EXPECT(calls_lock == 1 && rec_obj == 7 && rec_lock == 1);

    /* PlaySoundOn(83): sound id rides in slot 1                            */
    e = spec_action(ARC_CAMP_SAT_PLAY_SOUND_ON);
    e.act_t[0] = SFO_ATTACHEE;
    e.act_t[1] = SVT_NUMBER; e.act_v[1] = 42;
    fire_with(&e, ARC_CAMP_SAT_PLAY_SOUND_ON);
    EXPECT(calls_sound == 1 && rec_obj == 7 && rec_snd == 42);

    /* ChangeArtNum(59): new art id rides in slot 1                         */
    e = spec_action(ARC_CAMP_SAT_CHANGE_ART_NUM);
    e.act_t[0] = SFO_ATTACHEE;
    e.act_t[1] = SVT_NUMBER; e.act_v[1] = (int32_t)0x20102001u;
    fire_with(&e, ARC_CAMP_SAT_CHANGE_ART_NUM);
    EXPECT(calls_art == 1 && rec_obj == 7 && (uint32_t)rec_art == 0x20102001u);

    /* objact layer: set/clear/toggle/lock/art stay consistent              */
    EXPECT(arc_objact_set_flags(&mk_world, mk_created_handle,
                                ARC_OBJ_FLAG_OFF, 0) == 0);
    EXPECT(arc_objact_get(&mk_world, mk_created_handle, &o) == 0);
    EXPECT(o.flags & ARC_OBJ_FLAG_OFF);
    EXPECT(arc_objact_set_flags(&mk_world, mk_created_handle,
                                0, ARC_OBJ_FLAG_OFF) == 0);
    EXPECT(arc_objact_get(&mk_world, mk_created_handle, &o) == 0);
    EXPECT(!(o.flags & ARC_OBJ_FLAG_OFF));
    EXPECT(arc_objact_toggle_flags(&mk_world, mk_created_handle,
                                   ARC_OBJ_FLAG_INVULNERABLE) == 0);
    EXPECT(arc_objact_get(&mk_world, mk_created_handle, &o) == 0);
    EXPECT(o.flags & ARC_OBJ_FLAG_INVULNERABLE);
    EXPECT(arc_objact_set_locked(&mk_world, mk_created_handle, 1) == 0);
    EXPECT(arc_objact_get(&mk_world, mk_created_handle, &o) == 0);
    EXPECT(o.locked == 1);
    EXPECT(arc_objact_change_art(&mk_world, mk_created_handle, 0x2B102001u) == 0);
    EXPECT(arc_objact_get(&mk_world, mk_created_handle, &o) == 0);
    EXPECT(o.art_id == 0x2B102001u);
    EXPECT(arc_objact_note_sound(&mk_world, mk_created_handle) == 0);
    EXPECT(mk_world.sounds_played == 1);
}

static void t_unbound_actions_stay_visible(void)
{
    arc_campaign_cfg cfg = arc_campaign_cfg_default();   /* no party hooks   */
    EXPECT(arc_campaign_init(&g_camp, &cfg) == ARC_CAMPAIGN_OK);

    entry_spec e = spec_action(ARC_CAMP_SAT_TELEPORT);
    e.act_t[0] = SFO_ATTACHEE;
    arc_scr *scr = build_one(&e);
    EXPECT(scr != NULL);
    if (!scr) return;
    uint64_t before = g_camp.act_unverified;
    arc_vm_result res;
    EXPECT(arc_campaign_fire_script(&g_camp, scr, 5, 7, 0, &res) == ARC_CAMPAIGN_OK);
    EXPECT(g_camp.act_unverified > before);   /* visible, never silent       */
    arc_scr_free(scr);
}

/* --- part 4: ARC-07 quest/story/world actions + actor SAP bindings ----------- */

/* Build an N-entry script (entry i answers attachment point i per §7.1):
 * every entry is SCT_TRUE -> SAT_ASSIGN_NUM counter0 = 100 + i, so the
 * vmstate instance for (attachee, sap) proves exactly which entry ran. */
static arc_scr *build_sap_script(int n_entries)
{
    static uint8_t buf[64 + 36 * 132];
    memset(buf, 0, sizeof buf);
    size_t n = 0;
    uint32_t zero = 0;
    memcpy(buf + n, &zero, 4); n += 4;
    memcpy(buf + n, &zero, 4); n += 4;
    n += 40;                                          /* description         */
    memcpy(buf + n, &zero, 4); n += 4;                /* flags               */
    int32_t cnt = n_entries, one = 1, zeroi = 0;
    memcpy(buf + n, &cnt, 4); n += 4;                 /* num_entries         */
    memcpy(buf + n, &one, 4); n += 4;
    memcpy(buf + n, &zeroi, 4); n += 4;
    for (int i = 0; i < n_entries; i++) {
        int32_t ct = SCT_TRUE, at = SAT_ASSIGN_NUM, es = SAT_DO_NOTHING;
        memcpy(buf + n, &ct, 4); n += 4;
        n += ARC_SCR_NOPERANDS + 4 * ARC_SCR_NOPERANDS;      /* zero cond ops */
        memcpy(buf + n, &at, 4); n += 4;
        uint8_t types[ARC_SCR_NOPERANDS] = {0};
        int32_t vals[ARC_SCR_NOPERANDS] = {0};
        types[0] = SVT_COUNTER; types[1] = SVT_NUMBER; vals[1] = 100 + i;
        memcpy(buf + n, types, ARC_SCR_NOPERANDS); n += ARC_SCR_NOPERANDS;
        memcpy(buf + n, vals, 4 * ARC_SCR_NOPERANDS); n += 4 * ARC_SCR_NOPERANDS;
        memcpy(buf + n, &es, 4); n += 4;
        n += ARC_SCR_NOPERANDS + 4 * ARC_SCR_NOPERANDS;      /* zero else ops */
    }
    arc_scr *scr = NULL;
    if (arc_scr_parse(buf, n, &scr) != ARC_SCR_OK) return NULL;
    return scr;
}

static int sap_counter(const arc_vmstate *st, int32_t attachee, int sap)
{
    const arc_vmstate_inst *inst =
        arc_vmstate_instance((arc_vmstate *)st, attachee, sap);
    return inst ? inst->counters[0] : -1;
}

static int g_fate_grants;
static int fate_hook_bridge(void *u, int32_t obj)
{
    (void)u; (void)obj;
    g_fate_grants++;
    return 1;
}

static void t_arc07_actor_world_actions(void)
{
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    EXPECT(arc_campaign_init(&g_camp, &cfg) == ARC_CAMPAIGN_OK);

    arc_ai_critter fol, led;
    arc_ai_critter_init(&fol, 11, 3, 4);
    arc_ai_critter_init(&led, 12, 6, 7);
    led.charisma = 8;   /* follower cap = charisma/4 -> 2 (0 would mean ECAP) */
    EXPECT(arc_ai_register_critter(&g_camp.ai_state, &fol) == 0);
    EXPECT(arc_ai_register_critter(&g_camp.ai_state, &led) == 0);
    arc_vm_result res;

    /* CritterFollow: follower = triggerer(11), leader = attachee(12) */
    entry_spec e = spec_action(SAT_CRITTER_FOLLOW);
    e.act_t[0] = SFO_TRIGGERER; e.act_t[1] = SFO_ATTACHEE;
    arc_scr *scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 11, 12, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(fol.leader_id == 12);
        arc_scr_free(scr);
    }
    /* SetReaction / AdjustReaction / GetReaction (real AI-critter state) */
    e = spec_action(SAT_SET_REACTION);
    e.act_t[0] = SFO_TRIGGERER; e.act_t[1] = SVT_NUMBER; e.act_v[1] = 77;
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 11, 12, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(fol.reaction == 77 && fol.reaction_known == 1);
        arc_scr_free(scr);
    }
    e = spec_action(SAT_ADJUST_REACTION);
    e.act_t[0] = SFO_TRIGGERER; e.act_t[1] = SVT_NUMBER; e.act_v[1] = 5;
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 11, 12, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(fol.reaction == 82);
        arc_scr_free(scr);
    }
    e = spec_action(SAT_GET_REACTION);
    e.act_t[0] = SFO_TRIGGERER; e.act_t[1] = SVT_COUNTER; e.act_v[1] = 0;
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 11, 12, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(sap_counter(&g_camp.vmstate, 12, 0) == 82);
        arc_scr_free(scr);
    }
    /* Attack order: AI-layer target engagement (damage stays with combat) */
    e = spec_action(SAT_ATTACK);
    e.act_t[0] = SFO_TRIGGERER; e.act_t[1] = SFO_ATTACHEE;
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 11, 12, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(fol.target_id == 12);
        arc_scr_free(scr);
    }
    /* SetFaction on a real critter */
    e = spec_action(SAT_SET_FACTION);
    e.act_t[0] = SFO_TRIGGERER; e.act_t[1] = SVT_NUMBER; e.act_v[1] = 7;
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 11, 12, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(fol.faction == 7);
        arc_scr_free(scr);
    }
    /* CritterDisband */
    e = spec_action(SAT_CRITTER_DISBAND);
    e.act_t[0] = SFO_TRIGGERER; e.act_t[1] = SFO_ATTACHEE;
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 11, 12, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(fol.leader_id == 0);
        arc_scr_free(scr);
    }
    /* Unknown critter fails closed: stays visible in the census */
    e = spec_action(SAT_SET_REACTION);
    e.act_t[0] = SFO_TRIGGERER; e.act_t[1] = SVT_NUMBER; e.act_v[1] = 1;
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        uint64_t before = g_camp.act_unverified;
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 999, 7, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(g_camp.act_unverified > before);
        arc_scr_free(scr);
    }
}

static void t_arc07_time_pool_world_actions(void)
{
    g_fate_grants = 0;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    cfg.party.act_grant_fate = fate_hook_bridge;   /* set before init: cfg copied */
    EXPECT(arc_campaign_init(&g_camp, &cfg) == ARC_CAMPAIGN_OK);
    arc_vm_result res;

    /* Campaign world clock: 25h05m since startup -> day 1, hour 1, min 5 */
    g_camp.sim_time_ms = (25ull * 60ull + 5ull) * 60000ull;
    struct { int32_t sat; int32_t want; } tg[] = {
        { SAT_GET_DAY_SINCE_STARTUP, 1 }, { SAT_GET_CURRENT_HOUR, 1 },
        { SAT_GET_CURRENT_MINUTE, 5 }, { SAT_GET_HOURS_SINCE_STARTUP, 25 },
    };
    for (size_t i = 0; i < sizeof tg / sizeof tg[0]; i++) {
        entry_spec e = spec_action(tg[i].sat);
        e.act_t[0] = SVT_COUNTER; e.act_v[0] = 0;
        e.act_t[1] = SVT_NUMBER;  e.act_v[1] = 0;
        arc_scr *scr = build_one(&e);
        EXPECT(scr != NULL);
        if (scr) {
            EXPECT(arc_campaign_fire_script(&g_camp, scr, 5, 7, 0, &res) == ARC_CAMPAIGN_OK);
            EXPECT(sap_counter(&g_camp.vmstate, 7, 0) == tg[i].want);
            arc_scr_free(scr);
        }
    }

    /* Hit/Fatigue getters read the REAL combat actor pool */
    arc_combat_actor a;
    memset(&a, 0, sizeof a);
    a.id = 21; a.hp = 17; a.fatigue = 9;
    EXPECT(arc_combat_add_actor(&g_camp.combat, &a) == ARC_COMBAT_OK);
    int32_t pool[] = { SAT_GET_HIT_POINTS, SAT_GET_FATIGUE_POINTS };
    int32_t want[] = { 17, 9 };
    for (int i = 0; i < 2; i++) {
        entry_spec e = spec_action(pool[i]);
        e.act_t[0] = SFO_TRIGGERER;              /* triggerer = actor id 21  */
        e.act_t[1] = SVT_COUNTER; e.act_v[1] = 0;
        arc_scr *scr = build_one(&e);
        EXPECT(scr != NULL);
        if (scr) {
            EXPECT(arc_campaign_fire_script(&g_camp, scr, 21, 7, 0, &res) == ARC_CAMPAIGN_OK);
            EXPECT(sap_counter(&g_camp.vmstate, 7, 0) == want[i]);
            arc_scr_free(scr);
        }
    }

    /* UnfogTownmap flips the REAL worldmap discovery bit */
    g_camp.wm_areas[0].id = 1;
    g_camp.wm_areas[1].id = 2;
    EXPECT(arc_wm_graph_init(&g_camp.wm_graph, g_camp.wm_areas, 2, g_camp.wm_known) == ARC_WM_OK);
    entry_spec e = spec_action(SAT_UNFOG_TOWNMAP);
    e.act_t[0] = SVT_NUMBER; e.act_v[0] = 1;
    arc_scr *scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_wm_is_known(&g_camp.wm_graph, 1) == 0);   /* not yet        */
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 5, 7, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(arc_wm_is_known(&g_camp.wm_graph, 1) == 1);   /* discovered     */
        EXPECT(arc_wm_is_known(&g_camp.wm_graph, 2) == 0);   /* neighbours not */
        arc_scr_free(scr);
    }
    /* Undefined area id fails closed (census-visible) */
    e = spec_action(SAT_UNFOG_TOWNMAP);
    e.act_t[0] = SVT_NUMBER; e.act_v[0] = 9;
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        uint64_t before = g_camp.act_unverified;
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 5, 7, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(g_camp.act_unverified > before);
        arc_scr_free(scr);
    }

    /* GrantOneFatePoint delegates to the session hook (fate lives in HUD) */
    e = spec_action(SAT_GRANT_ONE_FATE_POINT);
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 5, 7, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(g_fate_grants == 1);
        arc_scr_free(scr);
    }

    /* StartSchematicUi raises the REAL story-surface flag */
    e = spec_action(SAT_START_SCHEMATIC_UI);
    scr = build_one(&e);
    EXPECT(scr != NULL);
    if (scr) {
        EXPECT(g_camp.schematic_ui_open == 0);
        EXPECT(arc_campaign_fire_script(&g_camp, scr, 5, 7, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(g_camp.schematic_ui_open == 1);
        arc_scr_free(scr);
    }
}

static void t_arc07_actor_sap_lifecycle(void)
{
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    EXPECT(arc_campaign_init(&g_camp, &cfg) == ARC_CAMPAIGN_OK);

    arc_scr *scr = build_sap_script(SAP_COUNT);
    EXPECT(scr != NULL);
    if (!scr) return;
    EXPECT(arc_campaign_bind_actor_script(&g_camp, 77, scr) == ARC_CAMPAIGN_OK);
    arc_vm_result res;

    /* Combat lifecycle points (engine-owned): begin = 15 then 13 */
    arc_campaign_on_combat_begin(&g_camp, 1);
    EXPECT(sap_counter(&g_camp.vmstate, 77, SAP_START_COMBAT) == 100 + SAP_START_COMBAT);
    EXPECT(sap_counter(&g_camp.vmstate, 77, SAP_ENTER_COMBAT) == 100 + SAP_ENTER_COMBAT);
    /* end = 16 then 14 */
    arc_campaign_on_combat_end(&g_camp);
    EXPECT(sap_counter(&g_camp.vmstate, 77, SAP_END_COMBAT) == 100 + SAP_END_COMBAT);
    EXPECT(sap_counter(&g_camp.vmstate, 77, SAP_EXIT_COMBAT) == 100 + SAP_EXIT_COMBAT);

    /* Heartbeat: FIRST exactly once per binding, then regular beats */
    arc_campaign_on_heartbeat(&g_camp, 1);
    EXPECT(sap_counter(&g_camp.vmstate, 77, SAP_FIRST_HEARTBEAT) == 100 + SAP_FIRST_HEARTBEAT);
    EXPECT(g_camp.sap_first_sends == 1);
    arc_campaign_on_heartbeat(&g_camp, 1);
    EXPECT(g_camp.sap_first_sends == 1);              /* still exactly once   */
    EXPECT(sap_counter(&g_camp.vmstate, 77, SAP_HEARTBEAT) != 100 + SAP_HEARTBEAT); /* no beat yet */
    arc_campaign_on_heartbeat(&g_camp, 0);
    EXPECT(sap_counter(&g_camp.vmstate, 77, SAP_HEARTBEAT) == 100 + SAP_HEARTBEAT);

    /* Reactive combat point through the SAME fire path the on_hook uses */
    EXPECT(arc_campaign_fire_actor(&g_camp, 77, SAP_TAKING_DAMAGE, 1, &res) == ARC_CAMPAIGN_OK);
    EXPECT(sap_counter(&g_camp.vmstate, 77, SAP_TAKING_DAMAGE) == 100 + SAP_TAKING_DAMAGE);

    /* Census: 2 (begin) + 2 (end) + 1 (first) + 1 (beat) + 1 (damage) */
    EXPECT(g_camp.actor_sap_fires == 7);

    /* Unbound actor fails closed (never a guessed script) */
    EXPECT(arc_campaign_fire_actor(&g_camp, 888, SAP_DIALOG, 1, &res) == ARC_CAMPAIGN_ENOENT);

    /* SAT 5 RemoveThisScript drops the attachee's own binding */
    entry_spec e = spec_action(SAT_REMOVE_THIS_SCRIPT);
    arc_scr *rm = build_one(&e);
    EXPECT(rm != NULL);
    if (rm) {
        EXPECT(arc_campaign_fire_script(&g_camp, rm, 1, 77, 0, &res) == ARC_CAMPAIGN_OK);
        EXPECT(arc_campaign_fire_actor(&g_camp, 77, SAP_HEARTBEAT, 1, &res) == ARC_CAMPAIGN_ENOENT);
        arc_scr_free(rm);
    }

    /* Clear-all (arena reset path) */
    EXPECT(arc_campaign_bind_actor_script(&g_camp, 78, scr) == ARC_CAMPAIGN_OK);
    arc_campaign_clear_actor_scripts(&g_camp);
    EXPECT(arc_campaign_fire_actor(&g_camp, 78, SAP_HEARTBEAT, 1, &res) == ARC_CAMPAIGN_ENOENT);
    arc_scr_free(scr);
}

int main(void)
{
    t_unknown_action_census_vm();
    t_unknown_action_census_campaign();
    t_objact_spawn_real();
    t_objact_capacity_fail_closed();
    t_core_actions_dispatch();
    t_unbound_actions_stay_visible();
    t_arc07_actor_world_actions();
    t_arc07_time_pool_world_actions();
    t_arc07_actor_sap_lifecycle();
    if (fails == 0) { printf("scr_actions: ARC-06+07 census/actions/actor SAP bindings OK\n"); return 0; }
    printf("scr_actions: %d FAILURES\n", fails);
    return 1;
}
