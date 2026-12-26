/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Co-op SA-19 player-owned action gate (B-111).
 *
 * A pure, deterministic, integer-only routing gate for the story/UI ownership
 * rules of docs/spec/player-owned-actions.md (SA-19, D-058, co-op rule 3):
 * which local player may act on which UI surface while two pads share one
 * simulation and one screen (D-035). It answers exactly one question —
 * "may this player perform this verb on this action category right now?" —
 * and holds the minimal bookkeeping the spec's boundary rules need: the
 * currently open P1-owned story surface, whether a merchant surface carries
 * dialogue, and whether P2's slot/device is present.
 *
 * Firm rules implemented (SA-19 §"Ownership and UI rules" + T-list):
 *   - Story surfaces are P1-owned: dialogue, quest (incl. unbotch), story
 *     barter, travel/world map, save/load. Every P2 verb on them (nav,
 *     confirm, cancel, shortcut — T-12 routing coverage) is denied; P1 is
 *     never restricted by this gate (T-1..T-5).
 *   - Personal overlays belong to the affected character's player: the
 *     companion's overlay is P2's even while a story surface is open (T-6);
 *     a player cannot open the other player's character overlay.
 *   - Non-story merchant barter without dialogue is the requesting player's
 *     action; any dialogue transfers the decision to P1 before a story
 *     choice can commit (T-7; simultaneous-modal arbitration stays P1 at the
 *     story boundary, SA19-S4).
 *   - Break is a session action of either player and closes the open story
 *     surface (T-9, D-012 rule 2); nothing here may soft-lock P1.
 *   - No delayed actions: a denied verb is counted and dropped, never
 *     queued, so a P2 confirm held across a surface open/close can never
 *     commit later (T-8). Slot/device loss keeps the surface with P1 and a
 *     reconnect replays nothing (T-10).
 *   - Automatic state changes (e.g. curse) are simulation events, not player
 *     input: never suppressed and never a player action (T-11). Unknown
 *     categories get the story boundary — P2 denied, nothing implemented by
 *     guessing (SA19-S1).
 *
 * UNVERIFIED (SA19-S2), isolated behind one named policy constant: whether a
 * dialogue-free progression purchase (training/spell buy for the companion)
 * exists at all. Until observed, P2 progression requests are denied and
 * counted (`ARC_COOP_OWNED_P2_PROGRESSION`, default 0).
 *
 * Integer math only (no float, D-026), zero heap, O(1) per query, no
 * rendering/SDL/VFS dependency; the host UI applies the verdict.
 */
#ifndef ARC_COOP_OWNED_H
#define ARC_COOP_OWNED_H

#include <stdint.h>

/* Local player identity for ownership questions (strict, non-zero). */
#define ARC_COOP_OWNER_P1 1
#define ARC_COOP_OWNER_P2 2

/* SA-19 action categories the gate routes (§"Ownership and UI rules" rows).
 * STORY_* are the P1-owned story surfaces; ORDER IS ABI for the stats array. */
typedef enum {
    ARC_COOP_CAT_DIALOGUE = 0,    /* story dialogue (P1-only, T-1) */
    ARC_COOP_CAT_QUEST,           /* quest UI incl. unbotch (T-2) */
    ARC_COOP_CAT_STORY_BARTER,    /* story-NPC barter (T-3) */
    ARC_COOP_CAT_TRAVEL,          /* world map open/travel (T-4) */
    ARC_COOP_CAT_SAVELOAD,        /* save/load slots (T-5) */
    ARC_COOP_CAT_MERCHANT,        /* non-story merchant barter (T-7) */
    ARC_COOP_CAT_OVERLAY,         /* personal character overlay (T-6) */
    ARC_COOP_CAT_PROGRESSION,     /* training/tech/spell buy (SA19-S2) */
    ARC_COOP_CAT_STATE,           /* automatic state change (T-11) */
    ARC_COOP_CAT_UNKNOWN,         /* unnamed packet category (SA19-S1) */
    ARC_COOP_CAT_COUNT
} arc_coop_owned_cat;

/* Input verbs; every supported P2 input route funnels through these so the
 * verdict is route-independent (T-12). */
typedef enum {
    ARC_COOP_VERB_NAV = 0,        /* navigate/select within the surface */
    ARC_COOP_VERB_CONFIRM,        /* commit/choose */
    ARC_COOP_VERB_CANCEL,         /* back out / close */
    ARC_COOP_VERB_SHORTCUT,       /* any fast/shortcut route */
    ARC_COOP_VERB_COUNT
} arc_coop_owned_verb;

/* Gate verdict for one (player, category, verb) request. */
typedef enum {
    ARC_COOP_OWN_ALLOW = 0,       /* the requesting player may act */
    ARC_COOP_OWN_DENY,            /* suppressed: wrong owner / boundary */
    ARC_COOP_OWN_TRANSFER_P1,     /* surface stays, decision moves to P1 (T-7) */
    ARC_COOP_OWN_NOT_INPUT        /* simulation event, not player input (T-11) */
} arc_coop_owned_verdict;

/* SA19-S2 policy switch: 1 would allow P2 dialogue-free progression
 * purchases for the companion. UNVERIFIED — must stay 0 until observed. */
#define ARC_COOP_OWNED_P2_PROGRESSION 0

/* Caller-allocated gate state; zero heap, deterministic decisions + counters. */
typedef struct {
    unsigned active_surface;      /* open P1-owned story cat, ARC_COOP_CAT_COUNT = none */
    int merchant_dialogue;        /* merchant surface carries dialogue (T-7) */
    int p2_present;               /* P2 slot/device present (T-10) */
    /* Stats (monotonic counters, deterministic; mirrored per category). */
    uint32_t allows;              /* ALLOW verdicts */
    uint32_t denies;              /* DENY verdicts */
    uint32_t deny_while_active;   /* DENY verdicts against the open surface */
    uint32_t transfers;           /* TRANSFER_P1 verdicts */
    uint32_t not_input;           /* NOT_INPUT verdicts */
    uint32_t breaks;              /* break() calls that closed a surface */
    uint32_t denied[ARC_COOP_CAT_COUNT]; /* per-category DENY counts */
} arc_coop_owned;

/* Reset the gate. p2_present != 0 marks P2's slot/device as joined. */
void arc_coop_owned_init(arc_coop_owned *g, int p2_present);

/* P1 opens/closes the P1-owned story surface `cat` (only the STORY_* subset;
 * a non-story cat is rejected with -1 and changes nothing). Opening a second
 * surface closes the first (one shared screen, D-035). */
int arc_coop_owned_open(arc_coop_owned *g, arc_coop_owned_cat cat);
int arc_coop_owned_close(arc_coop_owned *g);

/* Either player triggers break: closes the open story surface (T-9) and
 * counts it; a break with no surface open is a counted no-op. Never denied. */
void arc_coop_owned_break(arc_coop_owned *g);

/* Mark the merchant surface as carrying dialogue (1) or not (0) (T-7). */
void arc_coop_owned_set_merchant_dialogue(arc_coop_owned *g, int dialogue);

/* P2 slot/device join/leave (hot-plug, T-10). Leaving never closes or moves
 * an open P1-owned surface; joining replays no queued action (there is no
 * queue — T-8). */
void arc_coop_owned_set_p2(arc_coop_owned *g, int present);

/* The gate query: may `player` perform `verb` on `cat` right now?
 * `char_owner` (an ARC_COOP_OWNER_*) is only read for ARC_COOP_CAT_OVERLAY —
 * the player whose character the overlay inspects (T-6); pass P1 otherwise.
 * The decision is a pure function of the gate state; a DENY is final for
 * this request and nothing is remembered for later (T-8). */
arc_coop_owned_verdict arc_coop_owned_ask(arc_coop_owned *g, int player,
                                          arc_coop_owned_cat cat,
                                          arc_coop_owned_verb verb,
                                          int char_owner);

#endif
