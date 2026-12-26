/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-09 Magick and Tech core acceptance tests (docs/spec/magick-tech.md §15).
 * Synthetic fixtures built in code — no game data, no float, libc only (LEGAL §3).
 * Explicitly implements T-MT-1 through T-MT-9. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#include "game/magictech.h"
#include "fmt/mes.h"
#include "fmt/pro.h"
#include "fmt/object.h"
#include "core/timeevent.h"
#include "coop/owned.h"
#include "game/inventory.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* T-MT-1 — spell row re-parse (§14, §15) */
static void t_mt_1_spell_reparse(void) {
    /* §14 synthetic fixture: index 7, 9 ints */
    const char *mes_src =
        "{7}{4 0 1 8 2 30 1 12 0}\n"
        "{8}{1 2 3 4 5}\n"                   /* wrong arity: 5 ints */
        "{9}{1 2 abc 4 5 6 7 8 9}\n";        /* non-integer token */

    int err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_src, strlen(mes_src), &err);
    EXPECT(mes != NULL && err == 0);

    /* Entry 7: valid 9 ints */
    const arc_mes_entry *e7 = arc_mes_lookup(mes, 7);
    EXPECT(e7 != NULL);
    arc_mt_spell sp7;
    memset(&sp7, 0, sizeof(sp7));
    EXPECT(arc_mt_parse_spell_entry(e7, &sp7) == ARC_MT_OK);
    EXPECT(sp7.status == ARC_MT_OK);
    EXPECT(sp7.decoded == 1);
    EXPECT(sp7.unmapped == 0);
    EXPECT(sp7.has_unmapped_extra == 0);
    EXPECT(sp7.spell_index == 7);
    EXPECT(sp7.fatigue_cost == 4);
    EXPECT(sp7.maintain_cost == 0);
    EXPECT(sp7.target_kind == 1);
    EXPECT(sp7.range == 8);
    EXPECT(sp7.duration_kind == 2);
    EXPECT(sp7.duration == 30);
    EXPECT(sp7.resist_kind == 1);
    EXPECT(sp7.effect_id == 12);
    EXPECT(sp7.min_aptitude == 0);
    EXPECT(sp7.raw_text == e7->text && sp7.raw_len == e7->text_len);

    /* Byte-exact round-trip write */
    char line_buf[128];
    EXPECT(arc_mt_write_mes_line(sp7.spell_index, sp7.raw_text, sp7.raw_len,
                                line_buf, sizeof(line_buf)) == ARC_MT_OK);
    EXPECT(strcmp(line_buf, "{7}{4 0 1 8 2 30 1 12 0}\n") == 0);

    /* Entry 8: arity mismatch (5 ints) -> ARC_MT_EARITY, kept raw, unmapped = 1, decoded = 0 */
    const arc_mes_entry *e8 = arc_mes_lookup(mes, 8);
    EXPECT(e8 != NULL);
    arc_mt_spell sp8;
    memset(&sp8, 0, sizeof(sp8));
    EXPECT(arc_mt_parse_spell_entry(e8, &sp8) == ARC_MT_EARITY);
    EXPECT(sp8.status == ARC_MT_EARITY);
    EXPECT(sp8.decoded == 0);
    EXPECT(sp8.unmapped == 1);
    EXPECT(sp8.spell_index == 8);
    EXPECT(sp8.raw_text == e8->text && sp8.raw_len == e8->text_len);
    EXPECT(arc_mt_write_mes_line(sp8.spell_index, sp8.raw_text, sp8.raw_len,
                                line_buf, sizeof(line_buf)) == ARC_MT_OK);
    EXPECT(strcmp(line_buf, "{8}{1 2 3 4 5}\n") == 0);

    /* Entry 9: non-integer token */
    const arc_mes_entry *e9 = arc_mes_lookup(mes, 9);
    EXPECT(e9 != NULL);
    arc_mt_spell sp9;
    memset(&sp9, 0, sizeof(sp9));
    EXPECT(arc_mt_parse_spell_entry(e9, &sp9) == ARC_MT_EARITY);
    EXPECT(sp9.status == ARC_MT_EARITY);
    EXPECT(sp9.decoded == 0);
    EXPECT(sp9.unmapped == 1);

    arc_mes_free(mes);
}

/* T-MT-2 — schematic 3-int tuple (§3.3, §14, §15) */
static void t_mt_2_schematic_reparse(void) {
    const char *mes_src =
        "{4}{210 211 900}\n"
        "{5}{3 7 42}\n"
        "{6}{100 200}\n"           /* 2 ints: arity error */
        "{7}{1 2 3 4}\n"           /* 4 ints: arity error */
        "{8}{foo bar baz}\n";      /* non-int */

    int err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_src, strlen(mes_src), &err);
    EXPECT(mes != NULL && err == 0);

    /* Entry 4 */
    const arc_mes_entry *e4 = arc_mes_lookup(mes, 4);
    EXPECT(e4 != NULL);
    arc_mt_schematic sc4;
    memset(&sc4, 0, sizeof(sc4));
    EXPECT(arc_mt_parse_schematic_entry(e4, &sc4) == ARC_MT_OK);
    EXPECT(sc4.status == ARC_MT_OK);
    EXPECT(sc4.decoded == 1);
    EXPECT(sc4.unmapped == 0);
    EXPECT(sc4.schematic_index == 4);
    EXPECT(sc4.ingredient_a == 210 && sc4.ints[0] == 210);
    EXPECT(sc4.ingredient_b == 211 && sc4.ints[1] == 211);
    EXPECT(sc4.result_proto == 900 && sc4.ints[2] == 900);

    char line_buf[128];
    EXPECT(arc_mt_write_mes_line(sc4.schematic_index, sc4.raw_text, sc4.raw_len,
                                line_buf, sizeof(line_buf)) == ARC_MT_OK);
    EXPECT(strcmp(line_buf, "{4}{210 211 900}\n") == 0);

    /* Entry 5 */
    const arc_mes_entry *e5 = arc_mes_lookup(mes, 5);
    EXPECT(e5 != NULL);
    arc_mt_schematic sc5;
    memset(&sc5, 0, sizeof(sc5));
    EXPECT(arc_mt_parse_schematic_entry(e5, &sc5) == ARC_MT_OK);
    EXPECT(sc5.ingredient_a == 3 && sc5.ingredient_b == 7 && sc5.result_proto == 42);

    /* Entry 6 (2 ints) */
    const arc_mes_entry *e6 = arc_mes_lookup(mes, 6);
    EXPECT(e6 != NULL);
    arc_mt_schematic sc6;
    memset(&sc6, 0, sizeof(sc6));
    EXPECT(arc_mt_parse_schematic_entry(e6, &sc6) == ARC_MT_EARITY);
    EXPECT(sc6.decoded == 0 && sc6.unmapped == 1);
    EXPECT(arc_mt_write_mes_line(sc6.schematic_index, sc6.raw_text, sc6.raw_len,
                                line_buf, sizeof(line_buf)) == ARC_MT_OK);
    EXPECT(strcmp(line_buf, "{6}{100 200}\n") == 0);

    /* Entry 7 (4 ints) */
    const arc_mes_entry *e7 = arc_mes_lookup(mes, 7);
    EXPECT(e7 != NULL);
    arc_mt_schematic sc7;
    memset(&sc7, 0, sizeof(sc7));
    EXPECT(arc_mt_parse_schematic_entry(e7, &sc7) == ARC_MT_EARITY);
    EXPECT(sc7.decoded == 0 && sc7.unmapped == 1);

    /* Entry 8 (non-ints) */
    const arc_mes_entry *e8 = arc_mes_lookup(mes, 8);
    EXPECT(e8 != NULL);
    arc_mt_schematic sc8;
    memset(&sc8, 0, sizeof(sc8));
    EXPECT(arc_mt_parse_schematic_entry(e8, &sc8) == ARC_MT_EARITY);
    EXPECT(sc8.decoded == 0 && sc8.unmapped == 1);

    arc_mes_free(mes);
}

/* T-MT-3 — unknown column kept verbatim (§15) */
static void t_mt_3_unknown_column(void) {
    /* 10 integers: 9 known columns + 10th trailing token 999 */
    const char *mes_src = "{10}{4 0 1 8 2 30 1 12 0 999}\n";
    int err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_src, strlen(mes_src), &err);
    EXPECT(mes != NULL && err == 0);

    const arc_mes_entry *e10 = arc_mes_lookup(mes, 10);
    EXPECT(e10 != NULL);
    arc_mt_spell sp10;
    memset(&sp10, 0, sizeof(sp10));
    EXPECT(arc_mt_parse_spell_entry(e10, &sp10) == ARC_MT_OK);
    EXPECT(sp10.decoded == 1);
    EXPECT(sp10.has_unmapped_extra == 1);
    EXPECT(sp10.unmapped == 1);
    EXPECT(sp10.extra_raw != NULL && sp10.extra_len > 0);
    EXPECT(strncmp(sp10.extra_raw, "999", 3) == 0);

    /* Check all 9 known decoded fields */
    EXPECT(sp10.fatigue_cost == 4);
    EXPECT(sp10.maintain_cost == 0);
    EXPECT(sp10.target_kind == 1);
    EXPECT(sp10.range == 8);
    EXPECT(sp10.duration_kind == 2);
    EXPECT(sp10.duration == 30);
    EXPECT(sp10.resist_kind == 1);
    EXPECT(sp10.effect_id == 12);
    EXPECT(sp10.min_aptitude == 0);

    /* Reproduces line byte-for-byte */
    char line_buf[128];
    EXPECT(arc_mt_write_mes_line(sp10.spell_index, sp10.raw_text, sp10.raw_len,
                                line_buf, sizeof(line_buf)) == ARC_MT_OK);
    EXPECT(strcmp(line_buf, "{10}{4 0 1 8 2 30 1 12 0 999}\n") == 0);

    arc_mes_free(mes);
}

/* T-MT-4 — fatigue cost deduction & floor policy (§5, §15) */
static void t_mt_4_fatigue_cost(void) {
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 12345ULL);
    EXPECT(arc_mt_critter_add(&st, 1, 10, 0) == ARC_MT_OK);

    arc_mt_spell sp;
    memset(&sp, 0, sizeof(sp));
    sp.spell_index = 1;
    sp.fatigue_cost = 4;
    sp.duration_kind = ARC_MT_DUR_INSTANTANEOUS;

    /* Normal cast: 10 -> 6 */
    EXPECT(arc_mt_cast_spell(&st, 1, 1, &sp, 0, 1, NULL, 0) == ARC_MT_OK);
    const arc_mt_critter *c = arc_mt_critter_get_const(&st, 1);
    EXPECT(c && c->fatigue == 6);

    /* Free cast: costs 0 -> remains 6 */
    EXPECT(arc_mt_cast_spell(&st, 1, 1, &sp, 1, 1, NULL, 0) == ARC_MT_OK);
    c = arc_mt_critter_get_const(&st, 1);
    EXPECT(c && c->fatigue == 6);

    /* Now test Floor Policy: ARC_MT_FLOOR_BLOCK */
    /* Fatigue is 6, spell costs 10 -> blocked */
    sp.fatigue_cost = 10;
    EXPECT(arc_mt_cast_spell(&st, 1, 1, &sp, 0, 1, NULL, 0) == ARC_MT_ENOFATIGUE);
    c = arc_mt_critter_get_const(&st, 1);
    EXPECT(c && c->fatigue == 6 && c->collapsed == 0);

    /* Re-init with ARC_MT_FLOOR_COLLAPSE */
    arc_mt_state st2;
    arc_mt_state_init(&st2, ARC_MT_FLOOR_COLLAPSE, 12345ULL);
    EXPECT(arc_mt_critter_add(&st2, 1, 6, 0) == ARC_MT_OK);
    EXPECT(arc_mt_cast_spell(&st2, 1, 1, &sp, 0, 1, NULL, 0) == ARC_MT_OK);
    c = arc_mt_critter_get_const(&st2, 1);
    EXPECT(c && c->fatigue == 0 && c->collapsed == 1);
}

/* T-MT-5 — maintained drain on the fixed tick (§6.3, §15) */
static void t_mt_5_maintained_drain(void) {
    /* Run twice to verify determinism across runs */
    for (int run = 0; run < 2; run++) {
        arc_mt_state st;
        arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 42ULL);
        EXPECT(arc_mt_critter_add(&st, 1, 3, 0) == ARC_MT_OK); /* caster: fatigue 3 */
        EXPECT(arc_mt_critter_add(&st, 2, 10, 0) == ARC_MT_OK); /* target */

        arc_mt_spell sp;
        memset(&sp, 0, sizeof(sp));
        sp.spell_index = 20;
        sp.fatigue_cost = 0;
        sp.maintain_cost = 1;
        sp.duration_kind = ARC_MT_DUR_MAINTAINED;
        sp.effect_id = 55;

        EXPECT(arc_mt_cast_spell(&st, 1, 2, &sp, 0, 1, NULL, 0) == ARC_MT_OK);
        EXPECT(arc_mt_has_effect(&st, 2, 55) == 1);

        /* Tick 1: fatigue 3 -> 2 */
        EXPECT(arc_mt_tick_maintained(&st) == ARC_MT_OK);
        const arc_mt_critter *c = arc_mt_critter_get_const(&st, 1);
        EXPECT(c && c->fatigue == 2);
        EXPECT(arc_mt_has_effect(&st, 2, 55) == 1);

        /* Tick 2: fatigue 2 -> 1 */
        EXPECT(arc_mt_tick_maintained(&st) == ARC_MT_OK);
        c = arc_mt_critter_get_const(&st, 1);
        EXPECT(c && c->fatigue == 1);
        EXPECT(arc_mt_has_effect(&st, 2, 55) == 1);

        /* Tick 3: fatigue 1 -> 0, auto-drops spell and removes effect from target! */
        EXPECT(arc_mt_tick_maintained(&st) == ARC_MT_OK);
        c = arc_mt_critter_get_const(&st, 1);
        EXPECT(c && c->fatigue == 0);
        EXPECT(arc_mt_has_effect(&st, 2, 55) == 0);
    }

    /* Test explicit stop spell (StopSpell / SAT 130) */
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 42ULL);
    EXPECT(arc_mt_critter_add(&st, 1, 10, 0) == ARC_MT_OK);
    EXPECT(arc_mt_critter_add(&st, 2, 10, 0) == ARC_MT_OK);
    arc_mt_spell sp;
    memset(&sp, 0, sizeof(sp));
    sp.spell_index = 25;
    sp.fatigue_cost = 0;
    sp.maintain_cost = 2;
    sp.duration_kind = ARC_MT_DUR_MAINTAINED;
    sp.effect_id = 77;
    EXPECT(arc_mt_cast_spell(&st, 1, 2, &sp, 0, 1, NULL, 0) == ARC_MT_OK);
    EXPECT(arc_mt_has_effect(&st, 2, 77) == 1);

    EXPECT(arc_mt_stop_spell(&st, 1, 25) == ARC_MT_OK);
    EXPECT(arc_mt_has_effect(&st, 2, 77) == 0);
}

/* T-MT-6 — timed effect expiry via TimeEvent (§6.1, §6.4, §15) */
static void t_mt_6_timed_effect_expiry(void) {
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 99ULL);
    EXPECT(arc_mt_critter_add(&st, 1, 20, 0) == ARC_MT_OK);
    EXPECT(arc_mt_critter_add(&st, 2, 20, 0) == ARC_MT_OK);

    arc_timeevent_queue tq;
    EXPECT(arc_timeevent_queue_init(&tq, 32) == ARC_TIMEEVENT_OK);

    arc_mt_spell sp;
    memset(&sp, 0, sizeof(sp));
    sp.spell_index = 7;
    sp.fatigue_cost = 4;
    sp.duration_kind = ARC_MT_DUR_TIMED;
    sp.duration = 30;
    sp.effect_id = 12;

    uint64_t now_key = 100;
    EXPECT(arc_mt_cast_spell(&st, 1, 2, &sp, 0, 1, &tq, now_key) == ARC_MT_OK);

    /* Verify TimeEvent was enqueued at now_key + 30 = 130 */
    EXPECT(arc_timeevent_count(&tq) == 1);
    const arc_timeevent *ev = arc_timeevent_peek(&tq);
    EXPECT(ev != NULL && ev->fire_key == 130 && ev->kind == ARC_TIMEEVENT_KIND_SPELL_EXPIRE);

    /* Before expiry: target has active effect */
    EXPECT(arc_mt_has_effect(&st, 2, 12) == 1);
    const arc_mt_effect *eff = arc_mt_get_effect(&st, 2, 12);
    EXPECT(eff != NULL && eff->effect_id == 12 && eff->spell_index == 7);

    /* Effect record round-trips verbatim */
    uint8_t eff_buf[64];
    size_t eff_len = 0;
    EXPECT(arc_mt_pack_effect(eff, eff_buf, sizeof(eff_buf), &eff_len) == ARC_MT_OK);
    EXPECT(eff_len > 0);

    arc_mt_effect eff2;
    memset(&eff2, 0, sizeof(eff2));
    EXPECT(arc_mt_unpack_effect(&eff2, eff_buf, eff_len) == ARC_MT_OK);
    EXPECT(eff2.effect_id == eff->effect_id);
    EXPECT(eff2.spell_index == eff->spell_index);
    EXPECT(eff2.caster_id == eff->caster_id);
    EXPECT(eff2.duration_kind == eff->duration_kind);

    /* Advance time to 129: nothing drained */
    uint32_t drained = arc_timeevent_drain(&tq, 129, 0, arc_mt_timeevent_handler, &st);
    EXPECT(drained == 0);
    EXPECT(arc_mt_has_effect(&st, 2, 12) == 1);

    /* Advance time to 130: fires TimeEvent, handler removes effect exactly once */
    drained = arc_timeevent_drain(&tq, 130, 0, arc_mt_timeevent_handler, &st);
    EXPECT(drained == 1);
    EXPECT(arc_mt_has_effect(&st, 2, 12) == 0);

    /* Subsequent tick does not re-remove or fault */
    drained = arc_timeevent_drain(&tq, 150, 0, arc_mt_timeevent_handler, &st);
    EXPECT(drained == 0);
    EXPECT(arc_mt_has_effect(&st, 2, 12) == 0);

    arc_timeevent_queue_destroy(&tq);
}

/* T-MT-7 — aptitude integer maths & cross-penalty (§4, §15) */
static int mock_curve(void *user, int32_t aptitude, int is_tech_action) {
    (void)user;
    if (is_tech_action && aptitude > 0) return aptitude * 2;
    if (!is_tech_action && aptitude < 0) return (-aptitude) * 2;
    return 0;
}

static void t_mt_7_aptitude_maths(void) {
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 12345ULL);
    EXPECT(arc_mt_critter_add(&st, 1, 10, 0) == ARC_MT_OK);

    arc_mt_aptitude_config cfg = {
        .magick_delta = 3,
        .tech_delta = -2,
        .apt_min = -100,
        .apt_max = 100
    };

    /* Starting at 0: invest magick -> +3 */
    int32_t apt = 0;
    EXPECT(arc_mt_adjust_aptitude(&st, 1, 1, &cfg, &apt) == ARC_MT_OK);
    EXPECT(apt == 3);

    /* Then invest tech -> 3 + (-2) = 1 */
    EXPECT(arc_mt_adjust_aptitude(&st, 1, 0, &cfg, &apt) == ARC_MT_OK);
    EXPECT(apt == 1);

    /* Sector bias addition */
    int32_t eff = arc_mt_effective_aptitude(apt, -10, &cfg);
    EXPECT(eff == -9);

    /* Clamping to [apt_min, apt_max] */
    int32_t eff_clamped = arc_mt_effective_aptitude(95, 20, &cfg);
    EXPECT(eff_clamped == 100);

    /* Deterministic cross-penalty roll over injected curve + seeded PRNG across two runs */
    uint32_t results_run1[16];
    uint32_t results_run2[16];
    uint64_t prng1 = 777ULL;
    uint64_t prng2 = 777ULL;

    for (int i = 0; i < 16; i++) {
        results_run1[i] = (uint32_t)arc_mt_check_cross_penalty(25, 1, mock_curve, NULL, &prng1);
    }
    for (int i = 0; i < 16; i++) {
        results_run2[i] = (uint32_t)arc_mt_check_cross_penalty(25, 1, mock_curve, NULL, &prng2);
    }
    for (int i = 0; i < 16; i++) {
        EXPECT(results_run1[i] == results_run2[i]);
    }
}

/* Custom resolver for T-MT-8 unknown-bit test */
static arc_pro_wire_type resolver_stop_unknown(uint32_t object_type, uint32_t bit, void *user) {
    (void)object_type; (void)user;
    if (bit == 1) return ARC_PRO_WT_UNKNOWN; /* force stop at bit 1 */
    return arc_pro_default_wire(object_type, bit, user);
}

/* T-MT-8 — object round-trip & opaque-container fallback (§7.1, §15) */
static void t_mt_8_object_roundtrip(void) {
    /* Construct a minimal valid PRO header with version 0x77, objectType 2 (Container) */
    /* Header layout: version (4), protoId (24), objectId (24), objectType (4), bitmap (12) */
    uint8_t obj_raw[68];
    memset(obj_raw, 0, sizeof(obj_raw));
    /* version = 0x77 */
    obj_raw[0] = 0x77;
    /* protoId oidType = -1 (prototype) */
    obj_raw[4] = 0xFF; obj_raw[5] = 0xFF;
    /* objectType = 2 (bitmap_len = 12) */
    obj_raw[52] = 0x02;
    /* bitmap with bit 0 set (int32) */
    obj_raw[56] = 0x01;
    /* property value for bit 0: int32 = 0x12345678 */
    uint8_t prop_val[4] = { 0x78, 0x56, 0x34, 0x12 };

    uint8_t full_obj[72];
    memcpy(full_obj, obj_raw, 68);
    memcpy(full_obj + 68, prop_val, 4);

    uint8_t out_buf[128];
    size_t out_len = 0;
    int is_opaque = 0;

    /* Case A: Known wire types (ARC_PRO_OK) -> succeeds, preserves byte-for-byte */
    EXPECT(arc_mt_preserve_object_payload(full_obj, sizeof(full_obj), 0, 0,
                                         NULL, NULL,
                                         out_buf, sizeof(out_buf), &out_len,
                                         &is_opaque) == ARC_MT_OK);
    EXPECT(is_opaque == 0);
    EXPECT(out_len == sizeof(full_obj));
    EXPECT(memcmp(full_obj, out_buf, out_len) == 0);

    /* Case B: Unknown wire type with known container boundary -> opaque fallback */
    /* Set bit 1 in bitmap, which resolver_stop_unknown reports as ARC_PRO_WT_UNKNOWN */
    full_obj[56] = 0x03; /* bits 0 and 1 */
    EXPECT(arc_mt_preserve_object_payload(full_obj, sizeof(full_obj), 1, sizeof(full_obj),
                                         resolver_stop_unknown, NULL,
                                         out_buf, sizeof(out_buf), &out_len,
                                         &is_opaque) == ARC_MT_OK);
    EXPECT(is_opaque == 1);
    EXPECT(out_len == sizeof(full_obj));
    EXPECT(memcmp(full_obj, out_buf, out_len) == 0);

    /* Case C: Unknown wire type WITHOUT container boundary -> ARC_MT_ESTOP */
    out_len = 0;
    is_opaque = 0;
    EXPECT(arc_mt_preserve_object_payload(full_obj, sizeof(full_obj), 0, 0,
                                         resolver_stop_unknown, NULL,
                                         out_buf, sizeof(out_buf), &out_len,
                                         &is_opaque) == ARC_MT_ESTOP);
    EXPECT(is_opaque == 0);
}

/* T-MT-9 — co-op MagicTech routing (§7.4, §8, §15) */
static void t_mt_9_coop_routing(void) {
    arc_coop_owned gate;
    arc_coop_owned_init(&gate, 1); /* P2 present */

    arc_mt_coop coop;
    /* P1 PC = 1, P2 companion = 2, Real-Time */
    arc_mt_coop_init(&coop, 1, 2, 0, &gate);

    /* 1. Real-Time: P2 permitted companion spell only for companion */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 2, ARC_MT_ACTION_CAST,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_OK);
    /* P2 attempting to act as P1's PC -> denied */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 1, ARC_MT_ACTION_CAST,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_EDENIED);
    /* P2 attempting to act as other NPC 3 -> denied */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 3, ARC_MT_ACTION_CAST,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_EDENIED);

    /* 2. Turn-Based routing */
    coop.is_turn_based = 1;
    coop.current_turn_critter = 1; /* P1's turn */
    /* P2 acting on P1's turn -> denied (out of turn) */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 2, ARC_MT_ACTION_CAST,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_EDENIED);

    coop.current_turn_critter = 2; /* P2 companion's turn */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 2, ARC_MT_ACTION_CAST,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_OK);
    /* P2 acting as P1 PC even on P2 turn -> denied */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 1, ARC_MT_ACTION_CAST,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_EDENIED);

    /* 3. Story progression & dialogue are P1-only */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 2, ARC_MT_ACTION_PROGRESSION_BUY,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_EDENIED);
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 2, ARC_MT_ACTION_DIALOGUE_CHOICE,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_EDENIED);
    /* P1 commits progression & dialogue -> allowed */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P1, 1, ARC_MT_ACTION_PROGRESSION_BUY,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_OK);
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P1, 1, ARC_MT_ACTION_DIALOGUE_CHOICE,
                             ARC_MT_ORIGIN_PLAYER) == ARC_MT_OK);

    /* 4. Tech crafting preemption by story UI */
    arc_inv_world *w = arc_inv_world_create();
    int32_t companion_h;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &companion_h) == ARC_INV_OK);

    /* Create ingredient items: proto 210 and 211 */
    int32_t ing_a, ing_b;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &ing_a) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &ing_b) == ARC_INV_OK);
    uint32_t p210 = 210, p211 = 211;
    EXPECT(arc_inv_set_raw(w, ing_a, (const uint8_t *)&p210, sizeof(p210)) == ARC_INV_OK);
    EXPECT(arc_inv_set_raw(w, ing_b, (const uint8_t *)&p211, sizeof(p211)) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, companion_h, ing_a, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, companion_h, ing_b, 1) == ARC_INV_OK);
    EXPECT(arc_inv_collection_count(w, companion_h) == 2);

    arc_mt_schematic schem;
    memset(&schem, 0, sizeof(schem));
    schem.decoded = 1;
    schem.ingredient_a = 210;
    schem.ingredient_b = 211;
    schem.result_proto = 900;

    /* P1 opens story dialogue UI */
    EXPECT(arc_coop_owned_open(&gate, ARC_COOP_CAT_DIALOGUE) == 0);

    /* P2 companion craft commit attempted while story UI open -> denied & preempted! */
    int32_t result_h = 0;
    coop.is_turn_based = 0;
    EXPECT(arc_mt_coop_craft(&coop, ARC_COOP_OWNER_P2, 2, w, companion_h, &schem,
                            NULL, NULL, &result_h) == ARC_MT_EDENIED);
    /* Inventory not consumed! */
    EXPECT(arc_inv_collection_count(w, companion_h) == 2);

    /* 5. Automatic scripted effects apply during story lockout */
    EXPECT(arc_mt_coop_route(&coop, ARC_COOP_OWNER_P2, 2, ARC_MT_ACTION_CAST,
                             ARC_MT_ORIGIN_SIM) == ARC_MT_OK);

    /* 6. Close story UI and commit permitted companion craft */
    EXPECT(arc_coop_owned_close(&gate) == 0);
    EXPECT(arc_mt_coop_craft(&coop, ARC_COOP_OWNER_P2, 2, w, companion_h, &schem,
                            NULL, NULL, &result_h) == ARC_MT_OK);
    EXPECT(result_h != 0);
    /* Consumed 2 ingredients and added 1 result item -> count is 1 */
    EXPECT(arc_inv_collection_count(w, companion_h) == 1);

    arc_inv_world_destroy(w);
}

/* Minimal definition matching inventory.c internals to test insert failure rollback */
typedef struct {
    int alive;
    int is_prototype;
} test_obj_head;

struct arc_inv_world {
    test_obj_head *pool;
};

/* Regressions and bounds checks from review (Findings 1-10) */
static void test_mt_review_regressions(void) {
    /* Finding 1: Atomic crafting leaves ingredients intact if insert/create fails */
    {
        arc_inv_world *w = arc_inv_world_create();
        int32_t crafter;
        EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &crafter) == ARC_INV_OK);
        int32_t a, b;
        EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &a) == ARC_INV_OK);
        EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &b) == ARC_INV_OK);
        uint32_t pA = 100, pB = 101;
        EXPECT(arc_inv_set_raw(w, a, (const uint8_t *)&pA, sizeof(pA)) == ARC_INV_OK);
        EXPECT(arc_inv_set_raw(w, b, (const uint8_t *)&pB, sizeof(pB)) == ARC_INV_OK);
        EXPECT(arc_inv_insert(w, crafter, a, 0) == ARC_INV_OK);
        EXPECT(arc_inv_insert(w, crafter, b, 1) == ARC_INV_OK);
        EXPECT(arc_inv_collection_count(w, crafter) == 2);

        /* Temporarily mark crafter as prototype so arc_inv_insert of result fails with ARC_INV_ETYPE */
        ((struct arc_inv_world *)w)->pool[crafter - 1].is_prototype = 1;

        arc_mt_schematic sc;
        memset(&sc, 0, sizeof(sc));
        sc.decoded = 1;
        sc.ingredient_a = 100;
        sc.ingredient_b = 101;
        sc.result_proto = 500;

        int32_t out_res = 0;
        int rc = arc_mt_craft_schematic(w, crafter, &sc, NULL, NULL, &out_res);
        EXPECT(rc == ARC_INV_ETYPE);

        /* Restore is_prototype so we can inspect collection */
        ((struct arc_inv_world *)w)->pool[crafter - 1].is_prototype = 0;
        /* Crucial: ingredients a and b are NOT consumed/destroyed! */
        EXPECT(arc_inv_collection_count(w, crafter) == 2);
        EXPECT(arc_inv_collection_at(w, crafter, 0) == a);
        EXPECT(arc_inv_collection_at(w, crafter, 1) == b);

        arc_inv_world_destroy(w);
    }

    /* Finding 2 & 10: Negation overflow UB on INT32_MIN & NULL prng_state */
    {
        uint64_t prng = 42ULL;
        int pen = arc_mt_check_cross_penalty(INT32_MIN, 0, NULL, NULL, &prng);
        EXPECT(pen == 1); /* chance 100% -> always triggers */
        EXPECT(arc_mt_check_cross_penalty(INT32_MIN, 0, NULL, NULL, NULL) == 0);
        EXPECT(arc_mt_check_cross_penalty(INT32_MAX, 1, NULL, NULL, &prng) == 1);
    }

    /* Finding 3: Negative maintain_cost guard */
    {
        arc_mt_state st;
        arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 123ULL);
        EXPECT(arc_mt_critter_add(&st, 1, 10, 0) == ARC_MT_OK);
        EXPECT(arc_mt_critter_add(&st, 2, 10, 0) == ARC_MT_OK);
        arc_mt_spell sp_neg;
        memset(&sp_neg, 0, sizeof(sp_neg));
        sp_neg.spell_index = 50;
        sp_neg.duration_kind = ARC_MT_DUR_MAINTAINED;
        sp_neg.maintain_cost = -10; /* negative maintain cost */
        EXPECT(arc_mt_cast_spell(&st, 1, 2, &sp_neg, 0, 1, NULL, 0) == ARC_MT_OK);

        const arc_mt_critter *c1 = arc_mt_critter_get_const(&st, 1);
        EXPECT(c1 && c1->maintained[0].maintain_cost == 0); /* clamped to 0 */

        EXPECT(arc_mt_tick_maintained(&st) == ARC_MT_OK);
        c1 = arc_mt_critter_get_const(&st, 1);
        EXPECT(c1 && c1->fatigue == 10); /* not increased */
    }

    /* Finding 4: Buffer over-read guard in arc_mt_pack_effect */
    {
        arc_mt_effect eff_bad;
        memset(&eff_bad, 0, sizeof(eff_bad));
        eff_bad.raw_extra_len = ARC_MT_EFFECT_RAW_MAX + 10;
        uint8_t pbuf[64];
        size_t plen = 0;
        EXPECT(arc_mt_pack_effect(&eff_bad, pbuf, sizeof(pbuf), &plen) == ARC_MT_EINVAL);
    }

    /* Finding 5: Roll back TimeEvent and maintained slots on add_effect failure */
    {
        arc_mt_state st5;
        arc_mt_state_init(&st5, ARC_MT_FLOOR_BLOCK, 123ULL);
        EXPECT(arc_mt_critter_add(&st5, 1, 50, 0) == ARC_MT_OK);
        EXPECT(arc_mt_critter_add(&st5, 2, 50, 0) == ARC_MT_OK);

        /* Fill all 16 effect slots on target 2 */
        for (int i = 0; i < ARC_MT_MAX_EFFECTS; i++) {
            arc_mt_effect dum;
            memset(&dum, 0, sizeof(dum));
            dum.effect_id = 1000 + i;
            EXPECT(arc_mt_add_effect(&st5, 2, &dum) == ARC_MT_OK);
        }

        arc_timeevent_queue tq;
        EXPECT(arc_timeevent_queue_init(&tq, 32) == ARC_TIMEEVENT_OK);

        arc_mt_spell sp_timed;
        memset(&sp_timed, 0, sizeof(sp_timed));
        sp_timed.spell_index = 80;
        sp_timed.duration_kind = ARC_MT_DUR_TIMED;
        sp_timed.duration = 10;
        sp_timed.effect_id = 9999;

        EXPECT(arc_mt_cast_spell(&st5, 1, 2, &sp_timed, 0, 1, &tq, 100) == ARC_MT_EFULL);
        /* TimeEvent must be cancelled; 0 pending events in queue */
        EXPECT(arc_timeevent_count(&tq) == 0);
        arc_timeevent_queue_destroy(&tq);

        arc_mt_spell sp_maintained = {
            .spell_index = 81,
            .duration_kind = ARC_MT_DUR_MAINTAINED,
            .maintain_cost = 1,
            .effect_id = 9999,
        };
        EXPECT(arc_mt_cast_spell(&st5, 1, 2, &sp_maintained, 0, 1, NULL, 0) == ARC_MT_EFULL);
        const arc_mt_critter *caster = arc_mt_critter_get_const(&st5, 1);
        EXPECT(caster != NULL);
        if (caster) {
            for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
                EXPECT(!caster->maintained[i].active);
            }
        }
    }

    /* Finding 6: fire_key saturation at UINT64_MAX */
    {
        arc_timeevent_queue tq6;
        EXPECT(arc_timeevent_queue_init(&tq6, 32) == ARC_TIMEEVENT_OK);
        arc_mt_state st6;
        arc_mt_state_init(&st6, ARC_MT_FLOOR_BLOCK, 123ULL);
        EXPECT(arc_mt_critter_add(&st6, 1, 50, 0) == ARC_MT_OK);
        EXPECT(arc_mt_critter_add(&st6, 2, 50, 0) == ARC_MT_OK);

        arc_mt_spell sp_sat;
        memset(&sp_sat, 0, sizeof(sp_sat));
        sp_sat.spell_index = 81;
        sp_sat.duration_kind = ARC_MT_DUR_TIMED;
        sp_sat.duration = 100;
        sp_sat.effect_id = 81;

        EXPECT(arc_mt_cast_spell(&st6, 1, 2, &sp_sat, 0, 1, &tq6, UINT64_MAX - 5) == ARC_MT_OK);
        const arc_timeevent *ev6 = arc_timeevent_peek(&tq6);
        EXPECT(ev6 && ev6->fire_key == UINT64_MAX);
        arc_timeevent_queue_destroy(&tq6);
    }

    /* Finding 7: effective_aptitude int32 clamping with cfg == NULL */
    {
        EXPECT(arc_mt_effective_aptitude(INT32_MAX, 100, NULL) == INT32_MAX);
        EXPECT(arc_mt_effective_aptitude(INT32_MIN, -100, NULL) == INT32_MIN);
    }

    /* Finding 8: unpack_effect checks extra_len > ARC_MT_EFFECT_RAW_MAX first */
    {
        uint8_t unpack_buf[32];
        memset(unpack_buf, 0, sizeof(unpack_buf));
        unpack_buf[20] = 0xFF;
        unpack_buf[21] = 0xFF;
        unpack_buf[22] = 0xFF;
        unpack_buf[23] = 0xFF;
        arc_mt_effect eff_unp;
        EXPECT(arc_mt_unpack_effect(&eff_unp, unpack_buf, sizeof(unpack_buf)) == ARC_MT_ERANGE);
    }

    /* Finding 9: write_mes_line checks raw_len overflow */
    {
        char lbuf[64];
        EXPECT(arc_mt_write_mes_line(1, "x", SIZE_MAX - 5, lbuf, sizeof(lbuf)) == ARC_MT_ERANGE);
    }
}

/* ARC-21 (audit #4) — rules wiring: fate store, heal rule, skill rolls,
 * fail-closed Rules-row pickers (synthetic fixtures, no game data). */
static void t_arc21_rules_wiring(void) {
    /* fate store: set/take consumes exactly once, bits independent,
     * out-of-range indices and NULL are no-ops */
    uint32_t pend = 0;
    arc_mt_fate_set(&pend, ARC_MT_FATE_CRIT_ATTACK);
    arc_mt_fate_set(&pend, ARC_MT_FATE_MAX_SPELL);
    EXPECT(pend == ((1u << ARC_MT_FATE_CRIT_ATTACK) |
                    (1u << ARC_MT_FATE_MAX_SPELL)));
    EXPECT(arc_mt_fate_take(&pend, ARC_MT_FATE_CRIT_ATTACK) == 1);
    EXPECT(arc_mt_fate_take(&pend, ARC_MT_FATE_CRIT_ATTACK) == 0);
    EXPECT(pend == (1u << ARC_MT_FATE_MAX_SPELL));
    arc_mt_fate_set(&pend, ARC_MT_FATE_CHOICES); /* out of range: no-op */
    arc_mt_fate_set(&pend, -1);
    EXPECT(arc_mt_fate_take(&pend, ARC_MT_FATE_CHOICES) == 0);
    EXPECT(arc_mt_fate_take(NULL, ARC_MT_FATE_CRIT_ATTACK) == 0);
    arc_mt_fate_set(NULL, ARC_MT_FATE_CRIT_ATTACK);

    /* heal rule: 4 + 2/rank, rank-5 cap, fate crit = max curve */
    EXPECT(arc_mt_skill_heal_amount(0, 0) == ARC_MT_SKILL_HEAL_BASE);
    EXPECT(arc_mt_skill_heal_amount(1, 0) == 6);
    EXPECT(arc_mt_skill_heal_amount(3, 0) == 10);
    EXPECT(arc_mt_skill_heal_amount(5, 0) == 14);
    EXPECT(arc_mt_skill_heal_amount(9, 0) == 14); /* capped */
    EXPECT(arc_mt_skill_heal_amount(1, 1) == 14); /* fate crit */
    EXPECT(arc_mt_skill_heal_amount(-3, 0) == ARC_MT_SKILL_HEAL_BASE);

    /* skill rolls: untrained -> -1, fate crit -> 2, deterministic PRNG
     * (zero state self-seeds fixed), rank strictly helps */
    uint64_t z = 0;
    EXPECT(arc_mt_skill_roll(&z, 0, 0) == -1);
    EXPECT(arc_mt_skill_roll(&z, 2, 1) == 2);
    uint64_t a = 0, b = 0;
    int seq_a[8], seq_b[8];
    for (int i = 0; i < 8; i++) seq_a[i] = arc_mt_skill_roll(&a, 3, 0);
    for (int i = 0; i < 8; i++) seq_b[i] = arc_mt_skill_roll(&b, 3, 0);
    for (int i = 0; i < 8; i++) EXPECT(seq_a[i] == seq_b[i]);
    EXPECT(arc_mt_skill_roll(NULL, 3, 0) >= 0); /* no fault, valid result */
    uint64_t lo = 0, hi = 0;
    int wins_lo = 0, wins_hi = 0;
    for (int i = 0; i < 200; i++) {
        if (arc_mt_skill_roll(&lo, 1, 0) >= 1) wins_lo++;
        if (arc_mt_skill_roll(&hi, 5, 0) >= 1) wins_hi++;
    }
    EXPECT(wins_hi > wins_lo);
    EXPECT(wins_hi > 100);
    EXPECT(wins_lo > 40);

    /* spell-row picker: full-arity in-domain rows keyed by their own
     * index are accepted; unmapped extras, arity errors, foreign keys,
     * NULL entries and out-of-domain values fail closed */
    const char *mes_src =
        "{1}{5 0 0 10 1 0 0 101 0}\n"      /* valid                        */
        "{2}{5 0 9 10 1 0 0 102 0}\n"      /* target_kind 9: out of domain */
        "{3}{8 0 1 15 1 0 1 104 0}\n"      /* valid                        */
        "{4}{5 0 0 10 1 0 0 104 0 999}\n"  /* unmapped extra -> reject     */
        "{5}{1 2 3}\n";                    /* arity error -> reject        */
    int err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_src, strlen(mes_src), &err);
    EXPECT(mes != NULL && err == 0);
    arc_mt_spell sp;
    memset(&sp, 0, sizeof sp);
    EXPECT(arc_mt_pick_spell_row(arc_mes_lookup(mes, 1), 1, &sp) == 1);
    EXPECT(sp.spell_index == 1 && sp.fatigue_cost == 5 && sp.effect_id == 101);
    EXPECT(sp.raw_text == NULL && sp.raw_len == 0); /* no dangling span */
    EXPECT(arc_mt_pick_spell_row(arc_mes_lookup(mes, 2), 2, &sp) == 0);
    EXPECT(arc_mt_pick_spell_row(arc_mes_lookup(mes, 3), 3, &sp) == 1);
    EXPECT(sp.resist_kind == ARC_MT_RESIST_MAGIC);
    EXPECT(arc_mt_pick_spell_row(arc_mes_lookup(mes, 4), 4, &sp) == 0);
    EXPECT(arc_mt_pick_spell_row(arc_mes_lookup(mes, 5), 5, &sp) == 0);
    EXPECT(arc_mt_pick_spell_row(NULL, 1, &sp) == 0);
    EXPECT(arc_mt_pick_spell_row(arc_mes_lookup(mes, 3), 7, &sp) == 0);
    arc_mes_free(mes);

    /* schematic picker: positive proto triples accepted; negative protos,
     * arity errors and foreign keys fail closed */
    const char *sch_src =
        "{1}{2100 2101 5100}\n"
        "{2}{-3 7 42}\n"
        "{3}{3 7}\n"
        "{4}{2200 2201 5200}\n";
    arc_mes *smes = arc_mes_parse((const uint8_t *)sch_src, strlen(sch_src), &err);
    EXPECT(smes != NULL && err == 0);
    arc_mt_schematic sc;
    memset(&sc, 0, sizeof sc);
    EXPECT(arc_mt_pick_schematic_row(arc_mes_lookup(smes, 1), 1, &sc) == 1);
    EXPECT(sc.ingredient_a == 2100 && sc.ingredient_b == 2101 &&
           sc.result_proto == 5100 && sc.raw_text == NULL);
    EXPECT(arc_mt_pick_schematic_row(arc_mes_lookup(smes, 2), 2, &sc) == 0);
    EXPECT(arc_mt_pick_schematic_row(arc_mes_lookup(smes, 3), 3, &sc) == 0);
    EXPECT(arc_mt_pick_schematic_row(arc_mes_lookup(smes, 4), 4, &sc) == 1);
    EXPECT(arc_mt_pick_schematic_row(NULL, 1, &sc) == 0);
    arc_mes_free(smes);
}

/* ARC-30 — census key ranges (magick-tech.md §10.1): magictech.mes = 25
 * threshold rows under keys 10..34; schematic.mes = 7-entry record groups
 * [K..K+6] (bases K%10==0) under 2000..6076. Synthetic fixtures only. */
static void t_arc30_census_key_ranges(void) {
    /* threshold rows: keyed 10..34, exactly one int on the §4 aptitude
     * axis; wrong key / arity / domain / NULL fail closed */
    const char *thr_src =
        "{10}{-100}\n"   /* axis floor: valid                */
        "{11}{0}\n"      /* neutral: valid                   */
        "{12}{100}\n"    /* axis ceiling: valid              */
        "{13}{101}\n"    /* one past the axis: out of domain */
        "{14}{5 6}\n"    /* two ints: arity error            */
        "{15}{x}\n"      /* non-int: arity error             */
        "{16}{}\n";      /* empty: arity error               */
    int err = 0;
    arc_mes *tmes = arc_mes_parse((const uint8_t *)thr_src, strlen(thr_src), &err);
    EXPECT(tmes != NULL && err == 0);
    int32_t tv = 0;
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 10), 10, &tv) == 1);
    EXPECT(tv == -100);
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 11), 11, &tv) == 1);
    EXPECT(tv == 0);
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 12), 12, &tv) == 1);
    EXPECT(tv == 100);
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 13), 13, &tv) == 0);
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 14), 14, &tv) == 0);
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 15), 15, &tv) == 0);
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 16), 16, &tv) == 0);
    /* a valid row never adopts for a foreign key; keys outside the
     * census range 10..34 are refused outright */
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 10), 34, &tv) == 0);
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 10), 9, &tv) == 0);
    EXPECT(arc_mt_pick_threshold_row(arc_mes_lookup(tmes, 10), 35, &tv) == 0);
    EXPECT(arc_mt_pick_threshold_row(NULL, 10, &tv) == 0);
    arc_mes_free(tmes);

    /* schematic 7-entry record groups [K..K+6], bases %10==0 in
     * [2000..6076]: full-group validation, head triple adopted; any bad
     * member (negative proto, arity, missing key) fails the whole group */
    const char *grp_src =
        "{2000}{2100 2101 5100}\n"  /* group A head (adopted triple)      */
        "{2001}{1 2 3}\n"
        "{2002}{4 5 6}\n"
        "{2003}{7 8 9}\n"
        "{2004}{2 3 4}\n"
        "{2005}{5 6 7}\n"
        "{2006}{8 9 10}\n"
        "{2010}{2200 2201 5200}\n"  /* group B head                       */
        "{2011}{-3 7 42}\n"         /* negative proto -> group B rejected */
        "{2012}{1 2 3}\n"
        "{2013}{4 5 6}\n"
        "{2014}{7 8 9}\n"
        "{2015}{2 3 4}\n"
        "{2016}{5 6 7}\n"
        "{2020}{2300 2301 5300}\n"  /* group C head                       */
        "{2021}{1 2}\n"             /* arity error -> group C rejected    */
        "{2022}{1 2 3}\n"
        "{2023}{4 5 6}\n"
        "{2024}{7 8 9}\n"
        "{2025}{2 3 4}\n"
        "{2026}{5 6 7}\n"
        "{2030}{2400 2401 5400}\n"  /* group D head                       */
        "{2031}{1 2 3}\n"
        "{2032}{4 5 6}\n"
        "{2033}{7 8 9}\n"
        "{2034}{2 3 4}\n"
        "{2035}{5 6 7}\n";          /* group D missing key 2036 -> rejected */
    arc_mes *gmes = arc_mes_parse((const uint8_t *)grp_src, strlen(grp_src), &err);
    EXPECT(gmes != NULL && err == 0);
    arc_mt_schematic gsc;
    memset(&gsc, 0, sizeof gsc);
    /* the CALLER owns the MES lookups (entry-based module boundary);
     * look up one 7-entry group window per candidate base */
    const arc_mes_entry *ents[ARC_MT_SCHEM_GROUP_SIZE];
    for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++)
        ents[j] = arc_mes_lookup(gmes, 2000 + j);
    EXPECT(arc_mt_pick_schematic_group(ents, 2000, &gsc) == 1);
    EXPECT(gsc.schematic_index == 2000 && gsc.ingredient_a == 2100 &&
           gsc.ingredient_b == 2101 && gsc.result_proto == 5100 &&
           gsc.raw_text == NULL);
    for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++)
        ents[j] = arc_mes_lookup(gmes, 2010 + j);
    EXPECT(arc_mt_pick_schematic_group(ents, 2010, &gsc) == 0); /* neg proto */
    for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++)
        ents[j] = arc_mes_lookup(gmes, 2020 + j);
    EXPECT(arc_mt_pick_schematic_group(ents, 2020, &gsc) == 0); /* arity    */
    for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++)
        ents[j] = arc_mes_lookup(gmes, 2030 + j);
    EXPECT(arc_mt_pick_schematic_group(ents, 2030, &gsc) == 0); /* gap      */
    for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++)
        ents[j] = arc_mes_lookup(gmes, 2001 + j);
    EXPECT(arc_mt_pick_schematic_group(ents, 2001, &gsc) == 0); /* %10 != 0 */
    for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++)
        ents[j] = arc_mes_lookup(gmes, 1990 + j);
    EXPECT(arc_mt_pick_schematic_group(ents, 1990, &gsc) == 0); /* < 2000   */
    for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++)
        ents[j] = arc_mes_lookup(gmes, 6071 + j);
    EXPECT(arc_mt_pick_schematic_group(ents, 6071, &gsc) == 0); /* > 6070   */
    EXPECT(arc_mt_pick_schematic_group(NULL, 2000, &gsc) == 0);
    arc_mes_free(gmes);

    /* ARC-39: threshold band lookup + fallback */
    int32_t pos_thr[ARC_MT_THRESHOLD_COUNT];
    for (int i = 0; i < ARC_MT_THRESHOLD_COUNT; i++) pos_thr[i] = (i + 1) * 4;
    EXPECT(arc_mt_threshold_band(pos_thr, ARC_MT_THRESHOLD_COUNT, 0, 1) == 0);
    EXPECT(arc_mt_threshold_band(pos_thr, ARC_MT_THRESHOLD_COUNT, -50, 1) == 0);
    EXPECT(arc_mt_threshold_band(pos_thr, ARC_MT_THRESHOLD_COUNT, 50, 0) == 0);
    EXPECT(arc_mt_threshold_band(pos_thr, ARC_MT_THRESHOLD_COUNT, 50, 1) == 48);
    EXPECT(arc_mt_threshold_band(pos_thr, ARC_MT_THRESHOLD_COUNT, 100, 1) == 100);
    int32_t sym_thr[ARC_MT_THRESHOLD_COUNT];
    for (int i = 0; i < ARC_MT_THRESHOLD_COUNT; i++) sym_thr[i] = (i - 12) * 8;
    EXPECT(arc_mt_threshold_band(sym_thr, ARC_MT_THRESHOLD_COUNT, 40, 1) == 41);
    EXPECT(arc_mt_threshold_band(sym_thr, ARC_MT_THRESHOLD_COUNT, -40, 0) == 41);
    EXPECT(arc_mt_threshold_band(NULL, 0, 35, 1) == 35);
    EXPECT(arc_mt_threshold_band(NULL, 0, INT32_MIN, 0) == ARC_MT_THRESHOLD_MAX);
}

static arc_combat_actor *add_spell_actor(arc_combat *cb, uint32_t id, int controller)
{
    arc_combat_actor actor = {
        .id = id, .controller = controller, .hp = 20, .max_hp = 20,
        .fatigue = 30, .max_fatigue = 30, .ap = 5, .x = (int32_t)id,
    };
    EXPECT(arc_combat_add_actor(cb, &actor) == ARC_COMBAT_OK);
    return arc_combat_get_actor(cb, id);
}

static int cast_test_effect(arc_combat *cb, arc_mt_state *mt, uint32_t caster,
                            uint32_t target, arc_mt_fx_kind kind, uint32_t *flags)
{
    arc_mt_spell spell = {
        .effect_id = 1, .fatigue_cost = 2, .target_kind = ARC_MT_TARGET_SINGLE,
        .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
    };
    arc_mt_spell_fx fx = { .effect_id = 1, .kind = kind };
    return arc_mt_cast_spell_on_combat(cb, mt, caster, target, 1, &spell, &fx, 1,
                                       NULL, 0, 0, flags);
}

static arc_mt_maintained *cast_test_invisibility(arc_combat *cb, arc_mt_state *mt,
                                                uint32_t caster)
{
    arc_mt_spell spell = {
        .spell_index = 2, .effect_id = 2, .target_kind = ARC_MT_TARGET_SELF,
        .duration_kind = ARC_MT_DUR_MAINTAINED, .maintain_cost = 1,
    };
    arc_mt_spell_fx fx = { .effect_id = 2, .kind = ARC_MT_FX_INVIS };
    uint32_t flags = 0;
    EXPECT(arc_mt_cast_spell_on_combat(cb, mt, caster, 0, 1, &spell, &fx, 1,
                                       NULL, 0, 0, &flags) == ARC_MT_OK);
    EXPECT(flags == (ARC_MT_CAST_APPLIED | ARC_MT_CAST_INVIS));
    arc_mt_critter *critter = arc_mt_critter_get(mt, caster);
    return critter ? &critter->maintained[0] : NULL;
}

static void t_mt_hostile_spell_effects(void)
{
    const struct { arc_mt_fx_kind kind; uint32_t flag; } cases[] = {
        { ARC_MT_FX_CHARM, ARC_MT_CAST_CHARMED },
        { ARC_MT_FX_STUN, ARC_MT_CAST_STUNNED },
        { ARC_MT_FX_DISINTEGRATE, ARC_MT_CAST_DISINTEGRATED },
        { ARC_MT_FX_DISINTEGRATE, ARC_MT_CAST_DISINTEGRATED },
    };
    arc_combat cb;
    arc_mt_state mt;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        EXPECT(arc_combat_init(&cb, NULL, NULL) == ARC_COMBAT_OK);
        arc_mt_state_init(&mt, ARC_MT_FLOOR_COLLAPSE, 1);
        arc_combat_actor *caster = add_spell_actor(&cb, 1, ARC_COMBAT_CTRL_P2);
        arc_combat_actor *ally = add_spell_actor(&cb, 2, ARC_COMBAT_CTRL_P1);
        arc_combat_actor *enemy = add_spell_actor(&cb, 3, ARC_COMBAT_CTRL_AI);
        if (!caster || !ally || !enemy) return;
        uint32_t flags = UINT32_MAX;
        EXPECT(cast_test_effect(&cb, &mt, 1, 2, cases[i].kind, &flags) == ARC_MT_EDENIED);
        EXPECT(flags == 0 && caster->fatigue == 30);

        arc_mt_maintained *hold = cast_test_invisibility(&cb, &mt, 3);
        EXPECT(hold && hold->active);
        for (int d = 0; d < ARC_COMBAT_MAX_DAMAGE_TYPES; d++) enemy->dr[d] = INT32_MAX;
        enemy->invulnerable = i == 3;
        /* Verify that a lethal hit clears an existing knockout. */
        enemy->unconscious = i == 2;
        EXPECT(cast_test_effect(&cb, &mt, 1, 3, cases[i].kind, &flags) == ARC_MT_OK);
        EXPECT(flags == (ARC_MT_CAST_APPLIED | cases[i].flag));
        EXPECT(hold && !hold->active && caster->fatigue == 28);
        switch (cases[i].kind) {
        case ARC_MT_FX_CHARM:
            EXPECT(enemy->controller == ARC_COMBAT_CTRL_P2);
            EXPECT(cast_test_effect(&cb, &mt, 1, 3, ARC_MT_FX_STUN, &flags) == ARC_MT_EDENIED);
            EXPECT(flags == 0 && caster->fatigue == 28);
            break;
        case ARC_MT_FX_STUN:
            EXPECT(enemy->unconscious && enemy->ap == 0 && !enemy->dead);
            break;
        case ARC_MT_FX_DISINTEGRATE:
            EXPECT(enemy->hp == (enemy->invulnerable ? 1 : 0));
            EXPECT(enemy->dead == !enemy->invulnerable && !enemy->unconscious);
            break;
        default:
            break;
        }
    }
}

static void t_mt_resurrection(void)
{
    arc_combat cb;
    arc_mt_state mt;
    EXPECT(arc_combat_init(&cb, NULL, NULL) == ARC_COMBAT_OK);
    arc_mt_state_init(&mt, ARC_MT_FLOOR_COLLAPSE, 1);
    arc_combat_actor *caster = add_spell_actor(&cb, 1, ARC_COMBAT_CTRL_P1);
    arc_combat_actor *ally = add_spell_actor(&cb, 2, ARC_COMBAT_CTRL_P2);
    arc_combat_actor *enemy = add_spell_actor(&cb, 3, ARC_COMBAT_CTRL_AI);
    if (!caster || !ally || !enemy) return;
    uint32_t flags = UINT32_MAX;
    EXPECT(cast_test_effect(&cb, &mt, 1, 2, ARC_MT_FX_RESURRECT, &flags) == ARC_MT_ESTATE);
    EXPECT(flags == 0 && caster->fatigue == 30 && ally->hp == 20);
    enemy->dead = 1;
    enemy->hp = 0;
    EXPECT(cast_test_effect(&cb, &mt, 1, 3, ARC_MT_FX_RESURRECT, &flags) == ARC_MT_EDENIED);
    EXPECT(flags == 0 && caster->fatigue == 30 && enemy->dead);

    ally->dead = 1;
    ally->unconscious = 1;
    ally->hp = 0;
    ally->fatigue = -4;
    EXPECT(cast_test_effect(&cb, &mt, 1, 2, ARC_MT_FX_RESURRECT, &flags) == ARC_MT_OK);
    EXPECT(flags == (ARC_MT_CAST_APPLIED | ARC_MT_CAST_RESURRECTED));
    EXPECT(!ally->dead && !ally->unconscious && ally->hp == 10 && ally->fatigue == 15);
    EXPECT(caster->fatigue == 28);

    arc_mt_spell spell = {
        .effect_id = 1, .fatigue_cost = 2, .target_kind = ARC_MT_TARGET_AREA,
        .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
    };
    arc_mt_spell_fx fx = { .effect_id = 1, .kind = ARC_MT_FX_RESURRECT, .magnitude = 40 };
    uint32_t targets[] = { 1, 2, 3, 2 };
    ally->dead = 1;
    ally->hp = 0;
    caster->hp = 5;
    EXPECT(arc_mt_cast_spell_on_combat(&cb, &mt, 1, 0, 1, &spell, &fx, 1,
                                       targets, 4, 0, &flags) == ARC_MT_OK);
    EXPECT(flags == (ARC_MT_CAST_APPLIED | ARC_MT_CAST_RESURRECTED));
    EXPECT(!ally->dead && ally->hp == 20 && ally->fatigue == 15);
    EXPECT(caster->hp == 5 && caster->fatigue == 26 && enemy->dead);
    EXPECT(arc_mt_cast_spell_on_combat(&cb, &mt, 1, 0, 1, &spell, &fx, 1,
                                       targets, 4, 0, &flags) == ARC_MT_ENOENT);
    EXPECT(flags == 0 && caster->fatigue == 26);
}

static void t_mt_utility_spell_effects(void)
{
    arc_combat cb;
    arc_mt_state mt;
    arc_timeevent events[ARC_COMBAT_MAX_EFFECTS_PER_ACTOR + 2];
    arc_timeevent_queue q;
    arc_timeevent_queue_init_buf(&q, events, sizeof events / sizeof events[0]);
    EXPECT(arc_combat_init(&cb, NULL, &q) == ARC_COMBAT_OK);
    arc_mt_state_init(&mt, ARC_MT_FLOOR_COLLAPSE, 1);
    arc_combat_actor *caster = add_spell_actor(&cb, 1, ARC_COMBAT_CTRL_P1);
    arc_combat_actor *enemy = add_spell_actor(&cb, 2, ARC_COMBAT_CTRL_AI);
    if (!caster || !enemy) return;
    uint32_t flags = 0;
    EXPECT(cast_test_effect(&cb, &mt, 1, 2, ARC_MT_FX_UNLOCK, &flags) == ARC_MT_OK);
    EXPECT(flags == (ARC_MT_CAST_APPLIED | ARC_MT_CAST_UNLOCKED));
    EXPECT(cast_test_effect(&cb, &mt, 1, 2, ARC_MT_FX_TELEPORT, &flags) == ARC_MT_OK);
    EXPECT(flags == (ARC_MT_CAST_APPLIED | ARC_MT_CAST_TELEPORTED));
    EXPECT(caster->x == 1 && enemy->x == 2 && caster->fatigue == 26);
    EXPECT(cast_test_effect(&cb, &mt, 1, 2, ARC_MT_FX_INVIS, &flags) == ARC_MT_EDENIED);
    EXPECT(flags == 0 && caster->fatigue == 26);
    EXPECT(cast_test_effect(&cb, &mt, 1, 1, ARC_MT_FX_INVIS, &flags) == ARC_MT_OK);
    EXPECT(flags == (ARC_MT_CAST_APPLIED | ARC_MT_CAST_INVIS));

    for (int e = 0; e < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; e++) {
        arc_combat_effect_type type = e == 0 ? ARC_COMBAT_EFFECT_BUFF_TOHIT
                                             : ARC_COMBAT_EFFECT_BUFF_DMG;
        EXPECT(arc_combat_add_effect(&cb, 2, type, 2, ARC_DMG_NORMAL, 0, 5000,
                                     NULL) == ARC_COMBAT_OK);
    }
    EXPECT(arc_combat_add_effect(&cb, 1, ARC_COMBAT_EFFECT_BUFF_TOHIT, 3,
                                 ARC_DMG_NORMAL, 0, 5000, NULL) == ARC_COMBAT_OK);
    arc_mt_maintained *hold = cast_test_invisibility(&cb, &mt, 2);
    if (!hold) return;
    EXPECT(hold->active && hold->link_n == 0);

    /* A non-artifact link can overlap real effect IDs without owning them. */
    hold->link_n = 1;
    hold->link_ids[0] = UINT32_MAX;
    EXPECT(arc_mt_combat_tick_maintained(&cb, &mt, 1000) == 1);
    EXPECT(hold->active && enemy->fatigue == 29);
    hold->link_ids[0] = caster->effects[0].id;

    EXPECT(cast_test_effect(&cb, &mt, 1, 2, ARC_MT_FX_DISPEL, &flags) == ARC_MT_OK);
    EXPECT(flags == (ARC_MT_CAST_APPLIED | ARC_MT_CAST_DISPELLED));
    EXPECT(!hold->active && enemy->to_hit_mod == 0 && enemy->dmg_mod == 0);
    for (int e = 0; e < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; e++) {
        EXPECT(!enemy->effects[e].active);
    }
    EXPECT(arc_timeevent_count(&q) == 1 && caster->effects[0].active);
    EXPECT(caster->to_hit_mod == 3);
    EXPECT(cast_test_effect(&cb, &mt, 1, 1, ARC_MT_FX_DISPEL, &flags) == ARC_MT_OK);
    EXPECT(flags == (ARC_MT_CAST_APPLIED | ARC_MT_CAST_DISPELLED));
    EXPECT(arc_timeevent_count(&q) == 0 && caster->to_hit_mod == 0);
}

static void t_mt_collapsed_spell_effects(void)
{
    const arc_mt_fx_kind kinds[] = {
        ARC_MT_FX_UNLOCK, ARC_MT_FX_TELEPORT, ARC_MT_FX_CHARM, ARC_MT_FX_STUN,
        ARC_MT_FX_INVIS, ARC_MT_FX_DISINTEGRATE, ARC_MT_FX_RESURRECT, ARC_MT_FX_DISPEL,
    };
    arc_combat cb;
    arc_mt_state mt;
    EXPECT(arc_combat_init(&cb, NULL, NULL) == ARC_COMBAT_OK);
    arc_mt_state_init(&mt, ARC_MT_FLOOR_COLLAPSE, 1);
    arc_combat_actor *caster = add_spell_actor(&cb, 1, ARC_COMBAT_CTRL_P1);
    arc_combat_actor *enemy = add_spell_actor(&cb, 2, ARC_COMBAT_CTRL_AI);
    arc_combat_actor *corpse = add_spell_actor(&cb, 3, ARC_COMBAT_CTRL_P2);
    if (!caster || !enemy || !corpse) return;
    corpse->dead = 1;
    corpse->hp = 0;
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        caster->fatigue = 1;
        caster->unconscious = 0;
        uint32_t target = kinds[i] == ARC_MT_FX_INVIS ? 1u : 2u;
        if (kinds[i] == ARC_MT_FX_RESURRECT) target = 3;
        uint32_t flags = UINT32_MAX;
        EXPECT(cast_test_effect(&cb, &mt, 1, target, kinds[i], &flags) == ARC_MT_OK);
        EXPECT(flags == ARC_MT_CAST_COLLAPSED);
        EXPECT(caster->fatigue == 0 && caster->unconscious);
        EXPECT(enemy->controller == ARC_COMBAT_CTRL_AI && enemy->ap == 5);
        EXPECT(enemy->hp == 20 && !enemy->dead && !enemy->unconscious && corpse->dead);
    }
}

int main(void) {
    t_mt_1_spell_reparse();
    t_mt_2_schematic_reparse();
    t_mt_3_unknown_column();
    t_mt_4_fatigue_cost();
    t_mt_5_maintained_drain();
    t_mt_6_timed_effect_expiry();
    t_mt_7_aptitude_maths();
    t_mt_8_object_roundtrip();
    t_mt_9_coop_routing();
    test_mt_review_regressions();
    t_arc21_rules_wiring();
    t_arc30_census_key_ranges();
    t_mt_hostile_spell_effects();
    t_mt_resurrection();
    t_mt_utility_spell_effects();
    t_mt_collapsed_spell_effects();

    if (fails) {
        printf("test_magictech: %d FAILED\n", fails);
        return 1;
    }
    printf("test_magictech: OK (all 9 acceptance tests + regressions passed)\n");
    return 0;
}
