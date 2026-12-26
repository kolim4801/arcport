/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tests for the SA-19 player-owned action gate (B-111,
 * docs/spec/player-owned-actions.md). Pure synthetic requests — no engine,
 * no rendering, no SDL, no game data. Implements the spec's synthetic
 * acceptance T-list T-1..T-12 at unit level over a mock host that applies
 * each verdict immediately (no queue anywhere, T-8). */
#include <stdio.h>
#include <string.h>
#include "coop/owned.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const arc_coop_owned_verb verbs[] = {
    ARC_COOP_VERB_NAV, ARC_COOP_VERB_CONFIRM, ARC_COOP_VERB_CANCEL,
    ARC_COOP_VERB_SHORTCUT
};

/* T-1 — Dialogue: P2 nav/confirm/cancel/shortcut denied, P1 allowed. */
static void t1_dialogue(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    EXPECT(arc_coop_owned_open(&g, ARC_COOP_CAT_DIALOGUE) == 0);
    for (unsigned i = 0; i < sizeof verbs / sizeof verbs[0]; i++)
        EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_DIALOGUE,
                                  verbs[i], ARC_COOP_OWNER_P1) ==
               ARC_COOP_OWN_DENY);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, ARC_COOP_CAT_DIALOGUE,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_ALLOW);
    EXPECT(g.deny_while_active == 4);
    EXPECT(g.denied[ARC_COOP_CAT_DIALOGUE] == 4);
}

/* T-2 — Quest + unbotch: the restoring choice is P1's, any P2 verb denied. */
static void t2_quest(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    arc_coop_owned_open(&g, ARC_COOP_CAT_QUEST);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_QUEST,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, ARC_COOP_CAT_QUEST,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_ALLOW);
}

/* T-3 — Story barter: P2 item transfer denied against a story NPC. */
static void t3_story_barter(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    arc_coop_owned_open(&g, ARC_COOP_CAT_STORY_BARTER);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_STORY_BARTER,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
}

/* T-4 — Travel: P2 cannot open or navigate the world map. */
static void t4_travel(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    /* closed surface, P2 tries to OPEN travel: the category is P1-owned */
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_TRAVEL,
                              ARC_COOP_VERB_NAV, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
    arc_coop_owned_open(&g, ARC_COOP_CAT_TRAVEL);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_TRAVEL,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, ARC_COOP_CAT_TRAVEL,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_ALLOW);
}

/* T-5 — Save/load: open, slot navigation, overwrite, load all P1-only. */
static void t5_saveload(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    for (unsigned i = 0; i < sizeof verbs / sizeof verbs[0]; i++)
        EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_SAVELOAD,
                                  verbs[i], ARC_COOP_OWNER_P1) ==
               ARC_COOP_OWN_DENY);
    EXPECT(g.denied[ARC_COOP_CAT_SAVELOAD] == 4);
}

/* T-6 — Personal overlay priority: the companion overlay is P2's even while
 * P1's story surface is open; neither player opens the other's character. */
static void t6_overlay(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    arc_coop_owned_open(&g, ARC_COOP_CAT_DIALOGUE);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_OVERLAY,
                              ARC_COOP_VERB_NAV, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_ALLOW);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_OVERLAY,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY); /* P1's character is not P2's to inspect */
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, ARC_COOP_CAT_OVERLAY,
                              ARC_COOP_VERB_NAV, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_ALLOW); /* P1 keeps session-wide authority */
}

/* T-7 — Merchant-to-dialogue boundary: P2 completes a non-story transaction,
 * but any dialogue transfers the decision to P1 before a story commit. */
static void t7_merchant(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_MERCHANT,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_ALLOW);
    arc_coop_owned_set_merchant_dialogue(&g, 1);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_MERCHANT,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_TRANSFER_P1);
    EXPECT(g.transfers == 1);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, ARC_COOP_CAT_MERCHANT,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_ALLOW);
}

/* T-8 — No delayed actions: P2 holds confirm across a surface open/close;
 * every request is decided immediately and nothing fires later. */
static void t8_no_delayed(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_DIALOGUE,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
    arc_coop_owned_open(&g, ARC_COOP_CAT_DIALOGUE);  /* surface opens "late" */
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_DIALOGUE,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
    arc_coop_owned_close(&g);                        /* and closes again */
    /* No queued verdict flushed: only the two explicit denies counted. */
    EXPECT(g.denies == 2 && g.denied[ARC_COOP_CAT_DIALOGUE] == 2);
    EXPECT(g.allows == 0);
}

/* T-9 — Break exception: either player's break cancels the story surface;
 * nothing soft-locks; a break with no surface is a counted no-op. */
static void t9_break(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    arc_coop_owned_open(&g, ARC_COOP_CAT_DIALOGUE);
    arc_coop_owned_break(&g); /* P2 triggers break */
    EXPECT(g.breaks == 1);
    EXPECT(g.active_surface == (unsigned)ARC_COOP_CAT_COUNT);
    /* after the break, P2 non-story actions work again */
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_MERCHANT,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_ALLOW);
    arc_coop_owned_break(&g); /* nothing open: no-op */
    EXPECT(g.breaks == 1);
}

/* T-10 — Slot loss and reconnect: the surface stays with P1, a lost P2 has
 * no route, and a reconnect replays nothing. */
static void t10_slot_loss(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    arc_coop_owned_open(&g, ARC_COOP_CAT_SAVELOAD);
    arc_coop_owned_set_p2(&g, 0); /* device removed mid-surface */
    EXPECT(g.active_surface == (unsigned)ARC_COOP_CAT_SAVELOAD);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_SAVELOAD,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
    EXPECT(g.denies == 1);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, ARC_COOP_CAT_SAVELOAD,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_ALLOW); /* P1 keeps saving */
    arc_coop_owned_set_p2(&g, 1); /* reconnect */
    EXPECT(g.denies == 1);        /* no queued action flushed on rejoin */
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_OVERLAY,
                              ARC_COOP_VERB_NAV, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_ALLOW); /* own overlay works immediately */
}

/* T-11 — State events and unknown categories: automatic states are not
 * player input (never suppressed); unnamed categories hit the story
 * boundary — P2 denied, nothing guessed. */
static void t11_state_unknown(void)
{
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    arc_coop_owned_open(&g, ARC_COOP_CAT_DIALOGUE);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_STATE,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_NOT_INPUT); /* curse lands despite the surface */
    EXPECT(g.not_input == 1 && g.denies == 0);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, ARC_COOP_CAT_STATE,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_NOT_INPUT);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_UNKNOWN,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, ARC_COOP_CAT_UNKNOWN,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_ALLOW);
    /* SA19-S2: P2 progression stays denied behind the policy constant. */
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_PROGRESSION,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_DENY);
    /* malformed requests are never guessed at */
    EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, ARC_COOP_CAT_COUNT,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P2) ==
           ARC_COOP_OWN_DENY);
    EXPECT(arc_coop_owned_ask(&g, 3, ARC_COOP_CAT_DIALOGUE,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_DENY);
    /* only story cats open as surfaces */
    EXPECT(arc_coop_owned_open(&g, ARC_COOP_CAT_MERCHANT) == -1);
    EXPECT(g.active_surface == (unsigned)ARC_COOP_CAT_DIALOGUE);
}

/* T-12 — Routing coverage: every supported P2 input route (nav, confirm,
 * cancel, shortcut) is denied on every story surface T-1..T-5 covers. */
static void t12_routing(void)
{
    static const arc_coop_owned_cat story[] = {
        ARC_COOP_CAT_DIALOGUE, ARC_COOP_CAT_QUEST, ARC_COOP_CAT_STORY_BARTER,
        ARC_COOP_CAT_TRAVEL, ARC_COOP_CAT_SAVELOAD
    };
    arc_coop_owned g;
    arc_coop_owned_init(&g, 1);
    for (unsigned c = 0; c < sizeof story / sizeof story[0]; c++) {
        arc_coop_owned_open(&g, story[c]);
        for (unsigned i = 0; i < sizeof verbs / sizeof verbs[0]; i++) {
            EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P2, story[c],
                                      verbs[i], ARC_COOP_OWNER_P1) ==
                   ARC_COOP_OWN_DENY);
            EXPECT(arc_coop_owned_ask(&g, ARC_COOP_OWNER_P1, story[c],
                                      verbs[i], ARC_COOP_OWNER_P1) ==
                   ARC_COOP_OWN_ALLOW);
        }
        EXPECT(g.denied[story[c]] == 4);
        arc_coop_owned_close(&g);
    }
    EXPECT(g.denies == 20 && g.allows == 20);

    /* Determinism (D-025/D-026): the same scripted session twice gives
     * byte-identical counters. */
    {
        arc_coop_owned a, b;
        arc_coop_owned_init(&a, 1);
        arc_coop_owned_init(&b, 1);
        for (int rep = 0; rep < 2; rep++) {
            arc_coop_owned *g2 = rep ? &b : &a;
            arc_coop_owned_open(g2, ARC_COOP_CAT_QUEST);
            (void)arc_coop_owned_ask(g2, ARC_COOP_OWNER_P2,
                                     ARC_COOP_CAT_QUEST, ARC_COOP_VERB_NAV,
                                     ARC_COOP_OWNER_P1);
            (void)arc_coop_owned_ask(g2, ARC_COOP_OWNER_P2,
                                     ARC_COOP_CAT_MERCHANT,
                                     ARC_COOP_VERB_CONFIRM,
                                     ARC_COOP_OWNER_P2);
            arc_coop_owned_set_merchant_dialogue(g2, 1);
            (void)arc_coop_owned_ask(g2, ARC_COOP_OWNER_P2,
                                     ARC_COOP_CAT_MERCHANT,
                                     ARC_COOP_VERB_CONFIRM,
                                     ARC_COOP_OWNER_P2);
            arc_coop_owned_break(g2);
            (void)arc_coop_owned_ask(g2, ARC_COOP_OWNER_P2,
                                     ARC_COOP_CAT_STATE, ARC_COOP_VERB_CONFIRM,
                                     ARC_COOP_OWNER_P2);
        }
        EXPECT(memcmp(&a, &b, sizeof a) == 0);
    }
}

int main(void)
{
    t1_dialogue();
    t2_quest();
    t3_story_barter();
    t4_travel();
    t5_saveload();
    t6_overlay();
    t7_merchant();
    t8_no_delayed();
    t9_break();
    t10_slot_loss();
    t11_state_unknown();
    t12_routing();
    if (!fails) puts("coop_owned: OK");
    return fails != 0;
}
