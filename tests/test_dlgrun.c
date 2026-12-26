/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-122 / D-127 tests: SA-07 dialogue flow runner + SA-19 co-op story-UI gate
 * (docs/spec/fmt-dlg.md §4–§15, docs/spec/player-owned-actions.md).
 *
 * All `.dlg` text and `.scr` byte buffers are synthetic/invented fixtures
 * (including the fmt-dlg.md §14 5-entry gate-guard example); zero game data
 * (LEGAL.md §3). */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "coop/owned.h"
#include "core/artcache.h"
#include "script/dlg.h"
#include "script/dlgrun.h"
#include "script/scr.h"
#include "script/scrvfs.h"
#include "script/vm.h"
#include "vfs/vfs.h"

static int fails;
#define EXPECT(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

/* Invented fmt-dlg.md §14 5-entry gate-guard fixture (dialogue 500). */
static const char *const DLG_GATE_GUARD =
    "{10}{Halt! The gate is closed to strangers.}{}{0}{}{0}{}\n"
    "{20}{I mean no harm - let me pass.}{}{1}{}{40}{}\n"
    "{30}{Surely an exception can be made for me?}{1}{8}"
        "{<pc persuasion >= 3>}{50}{<npc reaction +5>}\n"
    "{40}{Hmph. Be quick about it, then.}{}{0}{}{0}{<open gate>}\n"
    "{50}{...very well. The gate is yours.}{}{0}{}{0}{<set global flag 42>}\n";

/* Mock world state driven by Test 1 / Test 4 / Test 5 DSL callbacks. */
typedef struct {
    int           pc_persuasion;
    int           gate_opened;
    int           npc_reaction;
    int           global_flag_42;
    int           barter_tx_p1;
    arc_coop_owned coop;
    int           use_coop;
} mock_world;

static int span_eq(const char *s, size_t n, const char *lit)
{
    size_t l = strlen(lit);
    return n == l && (n == 0 || memcmp(s, lit, n) == 0);
}

static int mock_eval_cond(void *user, const char *cond, size_t cond_len,
                          int *out_ok)
{
    const mock_world *w = user;
    if (span_eq(cond, cond_len, "<pc persuasion >= 3>")) {
        *out_ok = (w->pc_persuasion >= 3);
        return ARC_DLGRUN_OK;
    }
    return ARC_DLGRUN_EUNVERIFIED; /* unknown DSL token -> stop, never guess */
}

static int mock_exec_actions(void *user, const char *act, size_t act_len,
                             arc_dlg_subui *out_subui)
{
    mock_world *w = user;
    if (span_eq(act, act_len, "<open gate>")) {
        w->gate_opened++;
        return ARC_DLGRUN_OK;
    }
    if (span_eq(act, act_len, "<npc reaction +5>")) {
        w->npc_reaction += 5;
        return ARC_DLGRUN_OK;
    }
    if (span_eq(act, act_len, "<set global flag 42>")) {
        w->global_flag_42 = 1;
        return ARC_DLGRUN_OK;
    }
    if (span_eq(act, act_len, "<start barter>")) {
        *out_subui = ARC_DLGRUN_SUBUI_BARTER;
        return ARC_DLGRUN_OK;
    }
    if (span_eq(act, act_len, "<start training>")) {
        *out_subui = ARC_DLGRUN_SUBUI_TRAINING;
        return ARC_DLGRUN_OK;
    }
    if (span_eq(act, act_len, "<start schematic>")) {
        *out_subui = ARC_DLGRUN_SUBUI_SCHEMATIC;
        return ARC_DLGRUN_OK;
    }
    if (span_eq(act, act_len, "<start written>")) {
        *out_subui = ARC_DLGRUN_SUBUI_WRITTEN;
        return ARC_DLGRUN_OK;
    }
    return ARC_DLGRUN_EUNVERIFIED; /* unknown DSL token -> never guess */
}

/* SA-19 adapter callbacks binding `arc_coop_owned` (`arccoop`) to `dlgrun`. */
static arc_coop_owned_cat subui_to_coop_cat(arc_dlg_subui subui)
{
    switch (subui) {
    case ARC_DLGRUN_SUBUI_NONE:      return ARC_COOP_CAT_DIALOGUE;
    case ARC_DLGRUN_SUBUI_BARTER:    return ARC_COOP_CAT_STORY_BARTER;
    case ARC_DLGRUN_SUBUI_TRAINING:  return ARC_COOP_CAT_PROGRESSION;
    case ARC_DLGRUN_SUBUI_SCHEMATIC: return ARC_COOP_CAT_PROGRESSION;
    case ARC_DLGRUN_SUBUI_WRITTEN:   return ARC_COOP_CAT_DIALOGUE;
    default:                         return ARC_COOP_CAT_UNKNOWN;
    }
}

static int mock_gate_ask(void *user, int player, arc_dlg_subui subui,
                         arc_dlg_verb verb)
{
    mock_world *w = user;
    if (!w->use_coop) { return ARC_DLGRUN_GATE_ALLOW; }
    arc_coop_owned_verdict v = arc_coop_owned_ask(
        &w->coop, player, subui_to_coop_cat(subui),
        (arc_coop_owned_verb)verb, ARC_COOP_OWNER_P1);
    return (v == ARC_COOP_OWN_ALLOW) ? ARC_DLGRUN_GATE_ALLOW
                                     : ARC_DLGRUN_GATE_DENY;
}

static void mock_gate_open(void *user, arc_dlg_subui subui)
{
    mock_world *w = user;
    if (!w->use_coop) { return; }
    if (subui == ARC_DLGRUN_SUBUI_BARTER) {
        (void)arc_coop_owned_open(&w->coop, ARC_COOP_CAT_STORY_BARTER);
    } else {
        (void)arc_coop_owned_open(&w->coop, ARC_COOP_CAT_DIALOGUE);
    }
    arc_coop_owned_set_merchant_dialogue(&w->coop, 1); /* SA-19 T-7 */
}

static void mock_gate_close(void *user)
{
    mock_world *w = user;
    if (!w->use_coop) { return; }
    (void)arc_coop_owned_close(&w->coop);
}

static void mock_gate_break(void *user)
{
    mock_world *w = user;
    if (!w->use_coop) { return; }
    arc_coop_owned_break(&w->coop);
}

static void bind_mock_hooks(arc_dlg_runner_hooks *h, mock_world *w)
{
    memset(h, 0, sizeof *h);
    h->user         = w;
    h->eval_cond    = mock_eval_cond;
    h->exec_actions = mock_exec_actions;
    h->gate_ask     = mock_gate_ask;
    h->gate_open    = mock_gate_open;
    h->gate_close   = mock_gate_close;
    h->gate_break   = mock_gate_break;
}

/* =========================================================================
 * Test 1: fmt-dlg.md §14 5-entry gate-guard walked end-to-end + IQ/gender
 *         gates + negative-IQ "dumb-only" default + raw cp1252 female bytes
 * ========================================================================= */
static void test_1_gate_guard_and_gates(void)
{
    arc_dlg *dlg = NULL;
    EXPECT(arc_dlg_parse(DLG_GATE_GUARD, strlen(DLG_GATE_GUARD), &dlg) ==
           ARC_DLG_OK);
    EXPECT(dlg != NULL && arc_dlg_count(dlg) == 5);

    /* 1a. Normal PC (INT 5, gender 1, persuasion 0) -> sees only [20] ->
     *     picks 20 -> jumps to 40 (<open gate> fired) -> ends cleanly. */
    {
        mock_world w;
        memset(&w, 0, sizeof w);
        arc_dlg_runner_hooks hooks;
        bind_mock_hooks(&hooks, &w);
        arc_dlg_runner r;
        arc_dlg_runner_init(&r, &hooks);

        arc_dlg_pc pc = { 5, ARC_DLGRUN_GENDER_MALE, 0 };
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 100, 200, &pc) ==
               ARC_DLGRUN_OK);
        EXPECT(r.active == 1);
        EXPECT(r.triggerer == 100 && r.attachee == 200);
        EXPECT(r.npc != NULL && r.npc->num == 10);

        size_t nlen = 0;
        const char *ntxt = arc_dlg_runner_npc_text(&r, &nlen);
        EXPECT(ntxt != NULL &&
               span_eq(ntxt, nlen, "Halt! The gate is closed to strangers."));

        EXPECT(r.offered_count == 1 && r.offered[0] != NULL &&
               r.offered[0]->num == 20);
        EXPECT(r.offered_idx[0] == 1);
        size_t olen = 0;
        const char *otxt = arc_dlg_runner_option_text(&r, 0, &olen);
        EXPECT(otxt != NULL &&
               span_eq(otxt, olen, "I mean no harm - let me pass."));

        EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_OK);
        EXPECT(r.active == 0);
        EXPECT(r.end_reason == ARC_DLGRUN_END_NO_REPLIES);
        EXPECT(r.npc != NULL && r.npc->num == 40);
        ntxt = arc_dlg_runner_npc_text(&r, &nlen);
        EXPECT(ntxt != NULL &&
               span_eq(ntxt, nlen, "Hmph. Be quick about it, then."));
        EXPECT(w.gate_opened == 1);
        EXPECT(w.npc_reaction == 0 && w.global_flag_42 == 0);
        EXPECT(r.stats.starts == 1 && r.stats.steps == 2 &&
               r.stats.picks == 1 && r.stats.ended == 1);
    }

    /* 1b. Persuasive male PC (INT 8, gender 1, persuasion 3) -> sees [20, 30],
     *     navigates cursor to [1] (entry 30), confirms -> <npc reaction +5>,
     *     jumps to 50 -> <set global flag 42>, ends. */
    {
        mock_world w;
        memset(&w, 0, sizeof w);
        w.pc_persuasion = 3;
        arc_dlg_runner_hooks hooks;
        bind_mock_hooks(&hooks, &w);
        arc_dlg_runner r;
        arc_dlg_runner_init(&r, &hooks);

        arc_dlg_pc pc = { 8, ARC_DLGRUN_GENDER_MALE, 0 };
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 100, 200, &pc) ==
               ARC_DLGRUN_OK);
        EXPECT(r.active == 1 && r.offered_count == 2 &&
               r.offered[0] != NULL && r.offered[1] != NULL &&
               r.offered[0]->num == 20 && r.offered[1]->num == 30);
        EXPECT(r.selected == 0);

        EXPECT(arc_dlg_runner_nav(&r, ARC_DLGRUN_P1, 1) == ARC_DLGRUN_OK);
        EXPECT(r.selected == 1);
        /* Clamping at bounds: +10 stays at 1, -10 clamps back to 0. */
        EXPECT(arc_dlg_runner_nav(&r, ARC_DLGRUN_P1, 10) == ARC_DLGRUN_OK);
        EXPECT(r.selected == 1);
        EXPECT(arc_dlg_runner_confirm(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);

        EXPECT(r.active == 0);
        EXPECT(r.end_reason == ARC_DLGRUN_END_NO_REPLIES);
        EXPECT(r.npc != NULL && r.npc->num == 50);
        EXPECT(w.npc_reaction == 5);
        EXPECT(w.global_flag_42 == 1);
        EXPECT(w.gate_opened == 0);
    }

    /* 1c. Dull PC (INT 1 < 8, even with persuasion 5 & male) never sees 30. */
    {
        mock_world w;
        memset(&w, 0, sizeof w);
        w.pc_persuasion = 5;
        arc_dlg_runner_hooks hooks;
        bind_mock_hooks(&hooks, &w);
        arc_dlg_runner r;
        arc_dlg_runner_init(&r, &hooks);

        arc_dlg_pc pc = { 1, ARC_DLGRUN_GENDER_MALE, 0 };
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 1, 2, &pc) ==
               ARC_DLGRUN_OK);
        EXPECT(r.offered_count == 1 && r.offered[0] != NULL &&
               r.offered[0]->num == 20);
    }

    /* 1d. Female PC (gender 2 != 1, INT 10, persuasion 5) never sees 30. */
    {
        mock_world w;
        memset(&w, 0, sizeof w);
        w.pc_persuasion = 5;
        arc_dlg_runner_hooks hooks;
        bind_mock_hooks(&hooks, &w);
        arc_dlg_runner r;
        arc_dlg_runner_init(&r, &hooks);

        arc_dlg_pc pc = { 10, ARC_DLGRUN_GENDER_FEMALE, 1 };
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 1, 2, &pc) ==
               ARC_DLGRUN_OK);
        EXPECT(r.offered_count == 1 && r.offered[0] != NULL &&
               r.offered[0]->num == 20);
    }

    arc_dlg_free(dlg);

    /* 1e. Female NPC text variant with verbatim cp1252 / unmapped high bytes
     *     (0xE9 and 0x81, §9 / T-DLG-6) + negative-iq "dumb-only" option
     *     (S7d -> B-069) + PC option ending directly with response == 0. */
    {
        /* {10}{Good day, sir.}{Good day, madame \xE9\x81.}{0}{}{0}{}
         * {15}{Me go now.}{}{-3}{}{0}{}
         * {20}{Farewell.}{}{4}{}{0}{} */
        const char raw_dlg[] =
            "{10}{Good day, sir.}{Good day, madame \xE9\x81.}{0}{}{0}{}\n"
            "{15}{Me go now.}{}{-3}{}{0}{}\n"
            "{20}{Farewell.}{}{4}{}{0}{}\n";
        arc_dlg *d2 = NULL;
        EXPECT(arc_dlg_parse(raw_dlg, sizeof(raw_dlg) - 1, &d2) == ARC_DLG_OK);

        arc_dlg_runner r;
        arc_dlg_runner_init(&r, NULL);

        /* Female low-INT PC (INT 2 <= 3, gender 2): gets female variant bytes
         * verbatim and sees only the negative-iq option 15 ("Me go now."). */
        arc_dlg_pc fem_dumb = { 2, ARC_DLGRUN_GENDER_FEMALE, 1 };
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, d2, 10, 1, 2,
                                   &fem_dumb) == ARC_DLGRUN_OK);
        size_t len = 0;
        const char *txt = arc_dlg_runner_npc_text(&r, &len);
        const char expected_fem[] = "Good day, madame \xE9\x81.";
        EXPECT(txt != NULL && len == sizeof(expected_fem) - 1);
        if (txt && len == sizeof(expected_fem) - 1) {
            EXPECT(memcmp(txt, expected_fem, len) == 0);
            EXPECT((unsigned char)txt[17] == 0xE9u);
            EXPECT((unsigned char)txt[18] == 0x81u);
        }
        EXPECT(r.offered_count == 1 && r.offered[0] != NULL &&
               r.offered[0]->num == 15);
        /* Picking option 15 (response == 0) ends with END_RESPONSE_ZERO. */
        EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_OK);
        EXPECT(r.active == 0 && r.end_reason == ARC_DLGRUN_END_RESPONSE_ZERO);

        /* Male normal-INT PC (INT 6 >= 4): gets male `str` and sees only 20,
         * NOT the dumb-only option 15. */
        arc_dlg_pc male_norm = { 6, ARC_DLGRUN_GENDER_MALE, 0 };
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, d2, 10, 1, 2,
                                   &male_norm) == ARC_DLGRUN_OK);
        txt = arc_dlg_runner_npc_text(&r, &len);
        EXPECT(txt != NULL && span_eq(txt, len, "Good day, sir."));
        EXPECT(r.offered_count == 1 && r.offered[0] != NULL &&
               r.offered[0]->num == 20);

        arc_dlg_free(d2);
    }
}

/* =========================================================================
 * Test 2: S7a fail-safe stop on unhooked / unrecognised DSL spans
 * ========================================================================= */
static void test_2_dsl_failsafe(void)
{
    arc_dlg *dlg = NULL;
    EXPECT(arc_dlg_parse(DLG_GATE_GUARD, strlen(DLG_GATE_GUARD), &dlg) ==
           ARC_DLG_OK);

    /* 2a. With NULL hooks, non-empty condition on option 30 increments
     *     unverified_conds and NEVER offers option 30; choosing option 20
     *     reaches line 40 whose non-empty `<open gate>` increments
     *     unverified_actions without guessing effects. */
    {
        arc_dlg_runner r;
        arc_dlg_runner_init(&r, NULL);
        arc_dlg_pc pc = { 10, ARC_DLGRUN_GENDER_MALE, 0 };

        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 1, 2, &pc) ==
               ARC_DLGRUN_OK);
        EXPECT(r.offered_count == 1 && r.offered[0] != NULL &&
               r.offered[0]->num == 20);
        EXPECT(r.stats.unverified_conds == 1);
        EXPECT(r.stats.unverified_actions == 0);

        EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_OK);
        EXPECT(r.active == 0 && r.end_reason == ARC_DLGRUN_END_NO_REPLIES);
        EXPECT(r.stats.unverified_actions == 1);
    }

    /* 2b. With hooks installed, an unrecognised DSL token in conditions or
     *     actions bumps unverified_conds / unverified_actions and never
     *     guesses true; an NPC entry carrying an unverified condition stops
     *     cleanly with ARC_DLGRUN_EUNVERIFIED. */
    {
        const char *const unknown_dlg =
            "{10}{Opening.}{}{0}{}{0}{}\n"
            "{20}{Safe option.}{}{1}{}{40}{<mystery action 99>}\n"
            "{30}{Unknown gate.}{}{1}{<unknown_dsl_fn()>}{40}{}\n"
            "{40}{End line.}{}{0}{}{0}{}\n"
            "{60}{Conditional NPC.}{}{0}{<unverified_npc_cond>}{0}{}\n";
        arc_dlg *du = NULL;
        EXPECT(arc_dlg_parse(unknown_dlg, strlen(unknown_dlg), &du) ==
               ARC_DLG_OK);

        mock_world w;
        memset(&w, 0, sizeof w);
        arc_dlg_runner_hooks hooks;
        bind_mock_hooks(&hooks, &w);
        arc_dlg_runner r;
        arc_dlg_runner_init(&r, &hooks);
        arc_dlg_pc pc = { 8, ARC_DLGRUN_GENDER_MALE, 0 };

        /* Opening on NPC entry 60 with unrecognised condition stops cleanly. */
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, du, 60, 1, 2, &pc) ==
               ARC_DLGRUN_EUNVERIFIED);
        EXPECT(r.active == 0);
        EXPECT(r.stats.unverified_conds == 1);

        /* Opening on 10 withholds option 30 (unverified_conds -> 2) and offers
         * only option 20; picking 20 counts unverified_actions -> 1. */
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, du, 10, 1, 2, &pc) ==
               ARC_DLGRUN_OK);
        EXPECT(r.offered_count == 1 && r.offered[0] != NULL &&
               r.offered[0]->num == 20);
        EXPECT(r.stats.unverified_conds == 2);

        EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_OK);
        EXPECT(r.stats.unverified_actions == 1);
        EXPECT(r.active == 0 && r.end_reason == ARC_DLGRUN_END_NO_REPLIES);

        arc_dlg_free(du);
    }

    arc_dlg_free(dlg);
}

/* =========================================================================
 * Test 3: Empty offered auto-exit, dangling jumps, jump-to-PC-option, bounds
 * ========================================================================= */
static void test_3_edge_cases_and_jumps(void)
{
    const char *const edge_dlg =
        "{10}{I have nothing more to say.}{}{0}{}{0}{}\n"
        "{20}{Choose your path.}{}{0}{}{0}{}\n"
        "{21}{Jump to missing 999.}{}{1}{}{999}{}\n"
        "{22}{Jump to PC option 21.}{}{1}{}{21}{}\n";
    arc_dlg *dlg = NULL;
    EXPECT(arc_dlg_parse(edge_dlg, strlen(edge_dlg), &dlg) == ARC_DLG_OK);

    arc_dlg_runner r;
    arc_dlg_runner_init(&r, NULL);
    arc_dlg_pc pc = { 5, ARC_DLGRUN_GENDER_MALE, 0 };

    /* 3a. Empty offered set auto-exits immediately with END_NO_REPLIES. */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 1, 2, &pc) ==
           ARC_DLGRUN_OK);
    EXPECT(r.active == 0);
    EXPECT(r.end_reason == ARC_DLGRUN_END_NO_REPLIES);
    EXPECT(r.offered_count == 0);
    EXPECT(r.npc != NULL && r.npc->num == 10);

    /* Calling choose/nav on an inactive runner returns ARC_DLGRUN_ESTATE. */
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_ESTATE);
    EXPECT(arc_dlg_runner_nav(&r, ARC_DLGRUN_P1, 1) == ARC_DLGRUN_ESTATE);

    /* 3b. Missing start_num -> ENOENT; PC-option start_num -> ENOT_NPC. */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 777, 1, 2, &pc) ==
           ARC_DLGRUN_ENOENT);
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 21, 1, 2, &pc) ==
           ARC_DLGRUN_ENOT_NPC);
    EXPECT(r.stats.dangling_jumps == 0);

    /* 3c. Dangling response_val (999) -> ARC_DLGRUN_ENOENT + dangling_jumps++. */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 20, 1, 2, &pc) ==
           ARC_DLGRUN_OK);
    EXPECT(r.active == 1 && r.offered_count == 2);
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, -1) == ARC_DLGRUN_ESTATE);
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 2) == ARC_DLGRUN_ESTATE);
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_ENOENT);
    EXPECT(r.stats.dangling_jumps == 1);
    EXPECT(r.active == 0);

    /* 3d. Jumping to a PC-option line (iq > 0) -> ARC_DLGRUN_ENOT_NPC. */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 20, 1, 2, &pc) ==
           ARC_DLGRUN_OK);
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 1) == ARC_DLGRUN_ENOT_NPC);
    EXPECT(r.active == 0);

    /* 3e. NULL safety & strerror coverage. */
    EXPECT(arc_dlg_runner_open(NULL, ARC_DLGRUN_P1, dlg, 10, 0, 0, &pc) ==
           ARC_DLGRUN_EINVAL);
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, NULL, 10, 0, 0, &pc) ==
           ARC_DLGRUN_EINVAL);
    EXPECT(arc_dlg_runner_strerror(ARC_DLGRUN_OK) != NULL);
    EXPECT(arc_dlg_runner_strerror(ARC_DLGRUN_EINVAL) != NULL);
    EXPECT(arc_dlg_runner_strerror(ARC_DLGRUN_ENOENT) != NULL);
    EXPECT(arc_dlg_runner_strerror(ARC_DLGRUN_ENOT_NPC) != NULL);
    EXPECT(arc_dlg_runner_strerror(ARC_DLGRUN_ESTATE) != NULL);
    EXPECT(arc_dlg_runner_strerror(ARC_DLGRUN_EDENIED) != NULL);
    EXPECT(arc_dlg_runner_strerror(ARC_DLGRUN_EUNVERIFIED) != NULL);
    EXPECT(arc_dlg_runner_strerror(-999) != NULL);

    arc_dlg_free(dlg);
}

/* =========================================================================
 * Test 4: T-DLG-8 SA-19 Co-op Story-UI Ownership wired to real arc_coop_owned
 * ========================================================================= */
static void test_4_coop_ownership(void)
{
    const char *const story_dlg =
        "{10}{Care to trade or train, traveller?}{}{0}{}{0}{}\n"
        "{11}{Show me your goods.}{}{1}{}{30}{<start barter>}\n"
        "{12}{Train me in swordplay.}{}{1}{}{0}{<start training>}\n"
        "{13}{Just passing through.}{}{1}{}{40}{<set global flag 42>}\n"
        "{30}{Pleasure doing business.}{}{0}{}{0}{}\n"
        "{40}{Safe travels.}{}{0}{}{0}{}\n";
    arc_dlg *dlg = NULL;
    EXPECT(arc_dlg_parse(story_dlg, strlen(story_dlg), &dlg) == ARC_DLG_OK);

    mock_world w;
    memset(&w, 0, sizeof w);
    arc_coop_owned_init(&w.coop, 1 /* p2_present */);
    w.use_coop = 1;

    arc_dlg_runner_hooks hooks;
    bind_mock_hooks(&hooks, &w);
    arc_dlg_runner r;
    arc_dlg_runner_init(&r, &hooks);
    arc_dlg_pc pc = { 8, ARC_DLGRUN_GENDER_MALE, 0 };

    const int32_t p1_handle   = 1001;
    const int32_t p2_comp     = 2002; /* P2's assigned companion! */

    /* 4a. Before dialogue: P2 dialogue-free merchant transaction is allowed
     *     (SA-19 T-7 baseline). */
    EXPECT(arc_coop_owned_ask(&w.coop, ARC_COOP_OWNER_P2,
                              ARC_COOP_CAT_MERCHANT, ARC_COOP_VERB_CONFIRM,
                              ARC_COOP_OWNER_P2) == ARC_COOP_OWN_ALLOW);

    /* 4b. P2 attempts to open dialogue -> EDENIED, nothing opened. */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P2, dlg, 10, p2_comp, p2_comp,
                               &pc) == ARC_DLGRUN_EDENIED);
    EXPECT(r.active == 0);
    EXPECT(r.stats.p2_denied == 1);
    EXPECT(w.coop.denied[ARC_COOP_CAT_DIALOGUE] == 1);

    /* 4c. P1 opens dialogue ON P2's assigned companion (triggerer/attachee ==
     *     p2_comp, fmt-dlg.md §11 / T-DLG-8) -> allowed! */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, p1_handle, p2_comp,
                               &pc) == ARC_DLGRUN_OK);
    EXPECT(r.active == 1 && r.offered_count == 3);
    EXPECT(w.coop.active_surface == (unsigned)ARC_COOP_CAT_DIALOGUE);

    /* Opening dialogue transferred merchant boundary to P1 (T-7). */
    EXPECT(arc_coop_owned_ask(&w.coop, ARC_COOP_OWNER_P2,
                              ARC_COOP_CAT_MERCHANT, ARC_COOP_VERB_CONFIRM,
                              ARC_COOP_OWNER_P2) == ARC_COOP_OWN_TRANSFER_P1);
    EXPECT(w.coop.transfers == 1);

    /* Automatic simulation state changes (curse/quest, T-11) are NOT blocked. */
    EXPECT(arc_coop_owned_ask(&w.coop, ARC_COOP_OWNER_P2,
                              ARC_COOP_CAT_STATE, ARC_COOP_VERB_CONFIRM,
                              ARC_COOP_OWNER_P2) == ARC_COOP_OWN_NOT_INPUT);

    /* 4d. P2 attempts nav / choose / cancel / shortcut -> all EDENIED,
     *     denied[ARC_COOP_CAT_DIALOGUE] incremented, state untouched! */
    EXPECT(arc_dlg_runner_nav(&r, ARC_DLGRUN_P2, 1) == ARC_DLGRUN_EDENIED);
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P2, 2) == ARC_DLGRUN_EDENIED);
    EXPECT(arc_dlg_runner_cancel(&r, ARC_DLGRUN_P2) == ARC_DLGRUN_EDENIED);
    EXPECT(arc_dlg_runner_shortcut(&r, ARC_DLGRUN_P2, 0) == ARC_DLGRUN_EDENIED);
    EXPECT(r.active == 1 && r.selected == 0 && w.global_flag_42 == 0);
    EXPECT(r.stats.p2_denied == 5);
    EXPECT(w.coop.denied[ARC_COOP_CAT_DIALOGUE] == 5);
    EXPECT(w.coop.deny_while_active == 4);

    /* 4e. Story barter handoff (T-3 / T-7): P1 picks option 0 (<start barter>),
     *     transitioning to SUBUI_BARTER (with resume_num == 30). P2 is locked
     *     out of story barter; P1 transacts and closes sub-UI, resuming at 30
     *     which auto-exits cleanly. */
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_OK);
    EXPECT(r.active == 0 && r.end_reason == ARC_DLGRUN_END_SUBUI);
    EXPECT(r.subui == ARC_DLGRUN_SUBUI_BARTER && r.resume_num == 30);
    EXPECT(r.stats.barter_transfers == 1);
    EXPECT(w.coop.active_surface == (unsigned)ARC_COOP_CAT_STORY_BARTER);

    EXPECT(arc_dlg_runner_subui_act(&r, ARC_DLGRUN_P2,
                                    ARC_DLGRUN_VERB_CONFIRM) ==
           ARC_DLGRUN_EDENIED);
    EXPECT(w.coop.denied[ARC_COOP_CAT_STORY_BARTER] == 1);
    EXPECT(arc_dlg_runner_close_subui(&r, ARC_DLGRUN_P2) == ARC_DLGRUN_EDENIED);

    EXPECT(arc_dlg_runner_subui_act(&r, ARC_DLGRUN_P1,
                                    ARC_DLGRUN_VERB_CONFIRM) == ARC_DLGRUN_OK);
    w.barter_tx_p1++;
    EXPECT(arc_dlg_runner_close_subui(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);
    EXPECT(r.subui == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(r.npc != NULL && r.npc->num == 30);
    EXPECT(r.active == 0 && r.end_reason == ARC_DLGRUN_END_NO_REPLIES);
    /* Surface is now closed; nothing from P2 replayed after close (T-8)! */
    EXPECT(w.coop.active_surface == (unsigned)ARC_COOP_CAT_COUNT);
    EXPECT(w.barter_tx_p1 == 1 && w.global_flag_42 == 0);

    /* P2 holding confirm after closure gets denied/no-queue, mutates nothing. */
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P2, 0) == ARC_DLGRUN_EDENIED);
    EXPECT(w.global_flag_42 == 0);

    /* 4f. Story training handoff (T-7 / SA19-S2): P1 picks option 1
     *     (<start training>); P2 denied on PROGRESSION, P1 allowed & closes. */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, p1_handle, p2_comp,
                               &pc) == ARC_DLGRUN_OK);
    EXPECT(arc_dlg_runner_shortcut(&r, ARC_DLGRUN_P1, 1) == ARC_DLGRUN_OK);
    EXPECT(r.subui == ARC_DLGRUN_SUBUI_TRAINING);
    EXPECT(arc_dlg_runner_subui_act(&r, ARC_DLGRUN_P2,
                                    ARC_DLGRUN_VERB_CONFIRM) ==
           ARC_DLGRUN_EDENIED);
    EXPECT(w.coop.denied[ARC_COOP_CAT_PROGRESSION] == 1);
    EXPECT(arc_dlg_runner_subui_act(&r, ARC_DLGRUN_P1,
                                    ARC_DLGRUN_VERB_CONFIRM) == ARC_DLGRUN_OK);
    EXPECT(arc_dlg_runner_close_subui(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);
    EXPECT(r.subui == ARC_DLGRUN_SUBUI_NONE &&
           r.end_reason == ARC_DLGRUN_END_CLOSED);

    /* 4g. Global break (T-9): P1 opens dialogue, P2 triggers break -> closes
     *     cleanly with END_BREAK, breaks++, no option side effects! */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, p1_handle, p2_comp,
                               &pc) == ARC_DLGRUN_OK);
    EXPECT(arc_dlg_runner_break(&r, ARC_DLGRUN_P2) == ARC_DLGRUN_OK);
    EXPECT(r.active == 0 && r.end_reason == ARC_DLGRUN_END_BREAK);
    EXPECT(r.stats.breaks == 1 && w.coop.breaks == 1);
    EXPECT(w.coop.active_surface == (unsigned)ARC_COOP_CAT_COUNT);
    EXPECT(w.global_flag_42 == 0);

    /* 4h. SA-19 parity invariant: P1-only session vs P1+interleaved-P2-noise
     *     session commit identical story outcomes. */
    {
        mock_world w_clean, w_noisy;
        memset(&w_clean, 0, sizeof w_clean);
        memset(&w_noisy, 0, sizeof w_noisy);
        arc_coop_owned_init(&w_clean.coop, 1);
        arc_coop_owned_init(&w_noisy.coop, 1);
        w_clean.use_coop = 1;
        w_noisy.use_coop = 1;

        arc_dlg_runner_hooks hc, hn;
        bind_mock_hooks(&hc, &w_clean);
        bind_mock_hooks(&hn, &w_noisy);
        arc_dlg_runner rc, rn;
        arc_dlg_runner_init(&rc, &hc);
        arc_dlg_runner_init(&rn, &hn);

        /* Clean P1 run */
        EXPECT(arc_dlg_runner_open(&rc, ARC_DLGRUN_P1, dlg, 10, p1_handle,
                                   p2_comp, &pc) == ARC_DLGRUN_OK);
        EXPECT(arc_dlg_runner_choose(&rc, ARC_DLGRUN_P1, 2) == ARC_DLGRUN_OK);

        /* Noisy run with P2 spamming before, during, and after */
        (void)arc_dlg_runner_open(&rn, ARC_DLGRUN_P2, dlg, 10, p2_comp,
                                  p2_comp, &pc);
        EXPECT(arc_dlg_runner_open(&rn, ARC_DLGRUN_P1, dlg, 10, p1_handle,
                                   p2_comp, &pc) == ARC_DLGRUN_OK);
        (void)arc_dlg_runner_nav(&rn, ARC_DLGRUN_P2, 1);
        (void)arc_dlg_runner_choose(&rn, ARC_DLGRUN_P2, 0);
        (void)arc_dlg_runner_shortcut(&rn, ARC_DLGRUN_P2, 1);
        (void)arc_dlg_runner_cancel(&rn, ARC_DLGRUN_P2);
        EXPECT(arc_dlg_runner_choose(&rn, ARC_DLGRUN_P1, 2) == ARC_DLGRUN_OK);
        (void)arc_dlg_runner_choose(&rn, ARC_DLGRUN_P2, 0);

        EXPECT(w_clean.global_flag_42 == 1);
        EXPECT(w_clean.global_flag_42 == w_noisy.global_flag_42);
        EXPECT(w_clean.gate_opened == w_noisy.gate_opened);
        EXPECT(w_clean.npc_reaction == w_noisy.npc_reaction);
    }

    arc_dlg_free(dlg);
}

/* =========================================================================
 * Test 5: End-to-end arc_vm_fire(SAP_DIALOG) -> Dialog(4){500, 10} ->
 *         arc_dlg_store (arcscrvfs) -> arc_dlg_runner + determinism check
 * ========================================================================= */

typedef struct {
    uint8_t *b;
    size_t   n;
    size_t   cap;
} scr_buf;

static void sb_put(scr_buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) {
        x->cap = (x->n + n) * 2 + 256;
        x->b = realloc(x->b, x->cap);
    }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}

static void sb_u32(scr_buf *x, uint32_t v)
{
    uint8_t t[4] = {
        (uint8_t)v,
        (uint8_t)(v >> 8),
        (uint8_t)(v >> 16),
        (uint8_t)(v >> 24)
    };
    sb_put(x, t, 4);
}

static void sb_i32(scr_buf *x, int32_t v) { sb_u32(x, (uint32_t)v); }
static void sb_u8(scr_buf *x, uint8_t v)  { sb_put(x, &v, 1); }

static void sb_op44(scr_buf *x, int32_t type, const uint8_t ot[8],
                    const int32_t ov[8])
{
    sb_i32(x, type);
    for (int j = 0; j < 8; j++) { sb_u8(x, ot ? ot[j] : 0); }
    for (int j = 0; j < 8; j++) { sb_i32(x, ov ? ov[j] : 0); }
}

/* Build compiled script 1000 with 10 entries (0..9) so SAP_DIALOG (9) fires
 * SAT_DIALOG (4) with operands {dlg=500, line=10}. */
static void build_guard_scr(scr_buf *x)
{
    uint8_t desc[40] = {0};
    memcpy(desc, "gate_guard_dialog", 17);
    sb_u32(x, 0);               /* hdr_flags    */
    sb_u32(x, 0);               /* hdr_counters */
    sb_put(x, desc, 40);        /* description  */
    sb_u32(x, 0);               /* flags        */
    sb_i32(x, SAP_DIALOG + 1);  /* num_entries = 10 */
    sb_i32(x, SAP_DIALOG + 1);  /* max_entries = 10 */
    sb_i32(x, 0);               /* ptr          */

    for (int i = 0; i < SAP_DIALOG; i++) {
        sb_op44(x, SCT_TRUE, NULL, NULL);
        sb_op44(x, SAT_DO_NOTHING, NULL, NULL);
        sb_op44(x, SAT_DO_NOTHING, NULL, NULL);
    }
    uint8_t tags[8] = { SVT_NUMBER, SVT_NUMBER, 0 };
    int32_t vals[8] = { 500, 10, 0 };
    sb_op44(x, SCT_TRUE, NULL, NULL);
    sb_op44(x, SAT_DIALOG, tags, vals);
    sb_op44(x, SAT_DO_NOTHING, NULL, NULL);
}

static int store_acquire_dlg(void *store, int32_t dlg_num,
                             const arc_dlg **out_dlg, void **out_pin)
{
    arc_dlg_store *st = store;
    arc_cache_entry *e = NULL;
    int rc = arc_dlg_store_fetch(st, dlg_num, &e);
    if (rc != ARC_SCRVFS_OK || !e) { return -1; }
    *out_dlg = arc_dlg_store_dialog(e);
    *out_pin = e;
    return 0;
}

static void store_release_dlg(void *store, void *pin)
{
    arc_dlg_store_release((arc_dlg_store *)store, (arc_cache_entry *)pin);
}

typedef struct {
    mock_world           world;
    arc_dlg_runner_stats run_stats;
    uint64_t             bridge_requests;
    uint64_t             bridge_opened;
    int                  final_npc_num;
    arc_dlg_end_reason   end_reason;
} e2e_snapshot;

static void run_vm_to_dlg_once(arc_vfs *vfs, e2e_snapshot *snap)
{
    memset(snap, 0, sizeof *snap);
    snap->world.pc_persuasion = 3;
    arc_coop_owned_init(&snap->world.coop, 1);
    snap->world.use_coop = 1;

    arc_cache *cache = arc_cache_new(ARC_CACHE_DEFAULT_BUDGET, NULL);
    EXPECT(cache != NULL);
    arc_scr_store *sstore = arc_scr_store_new(vfs, cache);
    arc_dlg_store *dstore = arc_dlg_store_new(vfs, cache);
    EXPECT(sstore != NULL && dstore != NULL);

    arc_dlg_runner_hooks hooks;
    bind_mock_hooks(&hooks, &snap->world);
    arc_dlg_runner runner;
    arc_dlg_runner_init(&runner, &hooks);

    arc_dlg_runner_source src = {
        dstore, store_acquire_dlg, store_release_dlg
    };
    arc_dlg_pc pc = { 8, ARC_DLGRUN_GENDER_MALE, 0 };
    arc_dlg_vm_bridge bridge;
    arc_dlg_vm_bridge_init(&bridge, &runner, src, &pc);

    arc_cache_entry *se = NULL;
    EXPECT(arc_scr_store_fetch(sstore, 1000, &se) == ARC_SCRVFS_OK);
    const arc_scr *scr = arc_scr_store_script(se);
    EXPECT(scr != NULL);

    arc_vm_host host;
    memset(&host, 0, sizeof host);
    host.user         = &bridge;
    host.dialog_start = arc_dlg_runner_vm_dialog_start;

    arc_vm vm;
    arc_vm_init(&vm, scr, &host);
    arc_vm_result vr = arc_vm_fire(&vm, SAP_DIALOG, 101 /*PC*/, 202 /*guard*/);
    EXPECT(vr.fired == 1 && vr.halted == 0);
    EXPECT(bridge.requests == 1 && bridge.opened == 1 &&
           bridge.last_rc == ARC_DLGRUN_OK);
    EXPECT(runner.active == 1 && runner.dlg_num == 500);
    EXPECT(runner.npc != NULL && runner.npc->num == 10);
    EXPECT(runner.offered_count == 2);

    /* P2 attempts shortcut mid-conversation -> denied; P1 picks option 1 (30). */
    EXPECT(arc_dlg_runner_shortcut(&runner, ARC_DLGRUN_P2, 0) ==
           ARC_DLGRUN_EDENIED);
    EXPECT(arc_dlg_runner_choose(&runner, ARC_DLGRUN_P1, 1) == ARC_DLGRUN_OK);
    EXPECT(runner.active == 0 &&
           runner.end_reason == ARC_DLGRUN_END_NO_REPLIES);
    EXPECT(runner.npc != NULL && runner.npc->num == 50);

    snap->run_stats       = runner.stats;
    snap->bridge_requests = bridge.requests;
    snap->bridge_opened   = bridge.opened;
    snap->final_npc_num   = runner.npc ? runner.npc->num : -1;
    snap->end_reason      = runner.end_reason;

    arc_dlg_vm_bridge_close(&bridge);
    EXPECT(bridge.pinned == NULL);

    arc_scr_store_release(sstore, se);
    arc_scr_store_free(sstore);
    arc_dlg_store_free(dstore);
    arc_cache_free(cache);
}

static void test_5_vm_dialog_bridge_and_determinism(void)
{
    char root[128];
    snprintf(root, sizeof root, "/tmp/arcdlgrun_test_XXXXXX");
    if (!mkdtemp(root)) {
        perror("mkdtemp");
        fails++;
        return;
    }

    char data_dir[160];
    snprintf(data_dir, sizeof data_dir, "%s/data", root);
    EXPECT(mkdir(data_dir, 0777) == 0);

    char scr_path[224], dlg_path[224];
    snprintf(scr_path, sizeof scr_path, "%s/01000 - guard.scr", data_dir);
    snprintf(dlg_path, sizeof dlg_path, "%s/00500 - gate_guard.dlg", data_dir);

    scr_buf sb = {0};
    build_guard_scr(&sb);
    FILE *fs = fopen(scr_path, "wb");
    EXPECT(fs != NULL);
    if (fs) {
        EXPECT(fwrite(sb.b, 1, sb.n, fs) == sb.n);
        fclose(fs);
    }
    free(sb.b);

    FILE *fd = fopen(dlg_path, "wb");
    EXPECT(fd != NULL);
    if (fd) {
        size_t dl = strlen(DLG_GATE_GUARD);
        EXPECT(fwrite(DLG_GATE_GUARD, 1, dl, fd) == dl);
        fclose(fd);
    }

    char err[256];
    arc_vfs *vfs = arc_vfs_open(root, err, sizeof err);
    EXPECT(vfs != NULL);
    if (vfs) {
        e2e_snapshot run_a, run_b;
        run_vm_to_dlg_once(vfs, &run_a);
        run_vm_to_dlg_once(vfs, &run_b);

        EXPECT(run_a.world.npc_reaction == 5);
        EXPECT(run_a.world.global_flag_42 == 1);
        EXPECT(run_a.final_npc_num == 50);
        EXPECT(run_a.end_reason == ARC_DLGRUN_END_NO_REPLIES);

        /* Two-run byte-identical determinism check (D-025 / D-026). */
        EXPECT(memcmp(&run_a, &run_b, sizeof run_a) == 0);

        arc_vfs_close(vfs);
    }

    unlink(scr_path);
    unlink(dlg_path);
    rmdir(data_dir);
    rmdir(root);
}

/* =========================================================================
 * Test 6: Custom S7b/S7d/S7e hooks, INT_MIN UBSan guard, MAX_OFFERED bound,
 *         schematic/written sub-UIs, cancel & reset_stats
 * ========================================================================= */
static size_t rev_group_replies(void *user, const arc_dlg *dlg,
                                const arc_dlg_entry *current_npc,
                                const arc_dlg_entry **out, size_t cap)
{
    (void)user;
    const arc_dlg_entry *tmp[8];
    size_t n = arc_dlg_runner_default_group_replies(dlg, current_npc, tmp, 8);
    if (n > cap) { n = cap; }
    for (size_t i = 0; i < n; i++) {
        out[i] = tmp[n - 1 - i];
    }
    return n;
}

static int custom_iq_gate(void *user, int pc_int, int entry_iq)
{
    (void)user;
    (void)pc_int;
    (void)entry_iq;
    return 1;
}

static int custom_gender_gate(void *user, int pc_gender,
                              const arc_dlg_entry *entry)
{
    (void)user;
    (void)pc_gender;
    (void)entry;
    return 1;
}

static const char *custom_npc_text(void *user, const arc_dlg_entry *npc,
                                   const arc_dlg_pc *pc, size_t *len_out)
{
    (void)user;
    (void)npc;
    (void)pc;
    static const char override_txt[] = "CUSTOM_NPC";
    *len_out = sizeof(override_txt) - 1;
    return override_txt;
}

static void test_6_hooks_bounds_and_cancel(void)
{
    /* 6a. INT32_MIN in default_iq_gate must never trigger signed-overflow UB. */
    EXPECT(arc_dlg_runner_default_iq_gate(5, (-2147483647 - 1)) == 1);
    EXPECT(arc_dlg_runner_default_iq_gate(5, 0) == 0);

    /* 6b. Custom S7b/S7d/S7e hooks + SCHEMATIC/WRITTEN sub-UI + P1 cancel. */
    const char *const sub_dlg =
        "{10}{Base.}{}{0}{}{0}{}\n"
        "{11}{Read book.}{1}{99}{}{0}{<start written>}\n"
        "{12}{Inspect plan.}{2}{99}{}{0}{<start schematic>}\n";
    arc_dlg *dlg = NULL;
    EXPECT(arc_dlg_parse(sub_dlg, strlen(sub_dlg), &dlg) == ARC_DLG_OK);

    mock_world w;
    memset(&w, 0, sizeof w);
    arc_dlg_runner_hooks hooks;
    bind_mock_hooks(&hooks, &w);
    hooks.group_replies   = rev_group_replies;
    hooks.iq_gate         = custom_iq_gate;
    hooks.gender_gate     = custom_gender_gate;
    hooks.select_npc_text = custom_npc_text;

    arc_dlg_runner r;
    arc_dlg_runner_init(&r, &hooks);
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 1, 2, NULL) ==
           ARC_DLGRUN_OK);
    size_t len = 0;
    const char *txt = arc_dlg_runner_npc_text(&r, &len);
    EXPECT(txt != NULL && span_eq(txt, len, "CUSTOM_NPC"));
    /* Reversed grouping + custom IQ/gender gates offered [12, 11]. */
    EXPECT(r.offered_count == 2 && r.offered[0]->num == 12 &&
           r.offered[1]->num == 11);

    /* Choose 0 (12 -> SCHEMATIC), then cancel sub-UI as P1. */
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_OK);
    EXPECT(r.subui == ARC_DLGRUN_SUBUI_SCHEMATIC &&
           r.end_reason == ARC_DLGRUN_END_SUBUI);
    EXPECT(arc_dlg_runner_cancel(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);
    EXPECT(r.subui == ARC_DLGRUN_SUBUI_NONE &&
           r.end_reason == ARC_DLGRUN_END_CLOSED);

    /* Re-open, choose 1 (11 -> WRITTEN), transfer_merchant, cancel active. */
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 1, 2, NULL) ==
           ARC_DLGRUN_OK);
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 1) == ARC_DLGRUN_OK);
    EXPECT(r.subui == ARC_DLGRUN_SUBUI_WRITTEN);
    EXPECT(arc_dlg_runner_close_subui(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);

    EXPECT(arc_dlg_runner_transfer_merchant(&r) == ARC_DLGRUN_OK);
    EXPECT(r.stats.barter_transfers == 1);

    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, dlg, 10, 1, 2, NULL) ==
           ARC_DLGRUN_OK);
    EXPECT(arc_dlg_runner_cancel(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);
    EXPECT(r.active == 0 && r.end_reason == ARC_DLGRUN_END_CLOSED);

    arc_dlg_runner_reset_stats(&r);
    EXPECT(r.stats.starts == 0 && r.stats.barter_transfers == 0);
    arc_dlg_free(dlg);

    /* 6d. NPC voice index in Field 5 (`{1}...{1}{}`), and action-driven jump
     * (`jo 0 74`) on response_val == 0. */
    {
        const char *const voice_jump_dlg =
            "{1}{Welcome, friend.}{}{0}{1}{}{}\n"
            "{2}{Come with me.}{}{1}{}{0}{<join 74>}\n"
            "{74}{Gladly!}{}{0}{}{0}{}\n"
            "{75}{Farewell.}{}{1}{}{0}{}\n";
        arc_dlg *dv = NULL;
        EXPECT(arc_dlg_parse(voice_jump_dlg, strlen(voice_jump_dlg), &dv) == ARC_DLG_OK);
        mock_world wv;
        memset(&wv, 0, sizeof wv);
        arc_dlg_runner_hooks vh;
        bind_mock_hooks(&vh, &wv);
        arc_dlg_runner rv;
        arc_dlg_runner_init(&rv, &vh);
        arc_dlg_pc pcv = { 8, ARC_DLGRUN_GENDER_MALE, 0 };
        /* Numeric voice id '1' on NPC line 1 MUST NOT fail closed */
        EXPECT(arc_dlg_runner_open(&rv, ARC_DLGRUN_P1, dv, 1, 1, 2, &pcv) == ARC_DLGRUN_OK);
        EXPECT(rv.active == 1 && rv.offered_count == 1 && rv.offered[0]->num == 2);
        EXPECT(rv.stats.unverified_conds == 0);
        arc_dlg_free(dv);
    }

    /* 6c. > ARC_DLGRUN_MAX_OFFERED (40 options) bounded cleanly at 32. */
    char many_buf[4096];
    size_t pos = (size_t)snprintf(many_buf, sizeof many_buf,
                                  "{1}{Hub.}{}{0}{}{0}{}\n");
    for (int i = 0; i < 40; i++) {
        pos += (size_t)snprintf(many_buf + pos, sizeof many_buf - pos,
                                "{%d}{Opt.}{}{1}{}{0}{}\n", 2 + i);
    }
    arc_dlg *dmany = NULL;
    EXPECT(arc_dlg_parse(many_buf, pos, &dmany) == ARC_DLG_OK);
    arc_dlg_runner rm;
    arc_dlg_runner_init(&rm, NULL);
    arc_dlg_pc pc = { 5, ARC_DLGRUN_GENDER_MALE, 0 };
    EXPECT(arc_dlg_runner_open(&rm, ARC_DLGRUN_P1, dmany, 1, 0, 0, &pc) ==
           ARC_DLGRUN_OK);
    EXPECT(rm.offered_count == ARC_DLGRUN_MAX_OFFERED);
    EXPECT(arc_dlg_runner_option_at(&rm, ARC_DLGRUN_MAX_OFFERED - 1) != NULL);
    EXPECT(arc_dlg_runner_option_at(&rm, ARC_DLGRUN_MAX_OFFERED) == NULL);
    arc_dlg_free(dmany);
}

int main(void)
{
    test_1_gate_guard_and_gates();
    test_2_dsl_failsafe();
    test_3_edge_cases_and_jumps();
    test_4_coop_ownership();
    test_5_vm_dialog_bridge_and_determinism();
    test_6_hooks_bounds_and_cancel();

    if (fails) {
        printf("dlgrun: %d FAILURES\n", fails);
        return 1;
    }
    printf("dlgrun: OK\n");
    return 0;
}
