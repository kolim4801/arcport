/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Co-op SA-19 player-owned action gate (B-111) — see owned.h for the rules. */
#include "coop/owned.h"

#include <string.h>

/* The P1-owned story surfaces (SA-19 rows dialogue/quest/story barter/
 * travel/save-load). Everything else is routed, not owned. */
static int owned_is_story(arc_coop_owned_cat cat)
{
    return cat == ARC_COOP_CAT_DIALOGUE || cat == ARC_COOP_CAT_QUEST ||
           cat == ARC_COOP_CAT_STORY_BARTER || cat == ARC_COOP_CAT_TRAVEL ||
           cat == ARC_COOP_CAT_SAVELOAD;
}

void arc_coop_owned_init(arc_coop_owned *g, int p2_present)
{
    memset(g, 0, sizeof *g);
    g->active_surface = (unsigned)ARC_COOP_CAT_COUNT; /* none open */
    g->p2_present = (p2_present != 0);
}

int arc_coop_owned_open(arc_coop_owned *g, arc_coop_owned_cat cat)
{
    if (!owned_is_story(cat))
        return -1; /* not a P1-owned story surface */
    g->active_surface = (unsigned)cat; /* one shared screen: replaces any open one */
    g->merchant_dialogue = 0;          /* a fresh surface starts dialogue-free */
    return 0;
}

int arc_coop_owned_close(arc_coop_owned *g)
{
    int was_open = g->active_surface != (unsigned)ARC_COOP_CAT_COUNT;
    g->active_surface = (unsigned)ARC_COOP_CAT_COUNT;
    g->merchant_dialogue = 0;
    return was_open ? 0 : -1;
}

void arc_coop_owned_break(arc_coop_owned *g)
{
    if (g->active_surface != (unsigned)ARC_COOP_CAT_COUNT)
        g->breaks++;
    (void)arc_coop_owned_close(g); /* T-9: break cancels the story surface */
}

void arc_coop_owned_set_merchant_dialogue(arc_coop_owned *g, int dialogue)
{
    g->merchant_dialogue = (dialogue != 0);
}

void arc_coop_owned_set_p2(arc_coop_owned *g, int present)
{
    g->p2_present = (present != 0); /* surfaces stay with P1 either way (T-10) */
}

arc_coop_owned_verdict arc_coop_owned_ask(arc_coop_owned *g, int player,
                                          arc_coop_owned_cat cat,
                                          arc_coop_owned_verb verb,
                                          int char_owner)
{
    arc_coop_owned_verdict v = ARC_COOP_OWN_ALLOW;

    if (cat < 0 || cat >= ARC_COOP_CAT_COUNT || verb < 0 ||
        verb >= ARC_COOP_VERB_COUNT)
        return ARC_COOP_OWN_DENY; /* malformed request: never guessed at */

    /* Automatic state changes are simulation events, not player input (T-11):
     * reported as NOT_INPUT for either player, never suppressed or counted
     * as a deny. */
    if (cat == ARC_COOP_CAT_STATE) {
        g->not_input++;
        return ARC_COOP_OWN_NOT_INPUT;
    }

    /* P1 owns every story decision and is never restricted by this gate
     * (T-1..T-5); P1 also keeps acting while a surface is open. */
    if (player == ARC_COOP_OWNER_P1) {
        g->allows++;
        return ARC_COOP_OWN_ALLOW;
    }
    if (player != ARC_COOP_OWNER_P2)
        return ARC_COOP_OWN_DENY;

    /* --- below: P2 requests ------------------------------------------- */

    /* A P2 without slot/device has no input route at all (T-10). */
    if (!g->p2_present) {
        g->denies++;
        g->denied[cat]++;
        return ARC_COOP_OWN_DENY;
    }

    /* Story surfaces: every verb, every route denied (T-1..T-5, T-12). The
     * surface does not have to be the active one — the category itself is
     * P1-owned (e.g. P2 trying to OPEN travel, T-4). */
    if (owned_is_story(cat)) {
        g->denies++;
        if ((unsigned)cat == g->active_surface)
            g->deny_while_active++;
        g->denied[cat]++;
        return ARC_COOP_OWN_DENY;
    }

    switch (cat) {
    case ARC_COOP_CAT_OVERLAY:
        /* Personal overlay: the affected character's player acts (T-6). P2
         * inspects the companion even while P1's story surface is open; a
         * P1-character overlay is not P2's to open. */
        v = (char_owner == ARC_COOP_OWNER_P2) ? ARC_COOP_OWN_ALLOW
                                              : ARC_COOP_OWN_DENY;
        break;
    case ARC_COOP_CAT_MERCHANT:
        /* Non-story barter is the requesting player's transaction; any
         * dialogue transfers the decision to P1 before a story commit
         * (T-7, SA19-S4 keeps P1 authority at the boundary). */
        v = g->merchant_dialogue ? ARC_COOP_OWN_TRANSFER_P1
                                 : ARC_COOP_OWN_ALLOW;
        break;
    case ARC_COOP_CAT_PROGRESSION:
        /* Training/tech/spell buy: any dialogue is P1's; a dialogue-free
         * route is UNVERIFIED (SA19-S2) so P2 is denied behind the policy
         * constant — never granted by guessing. */
        v = ARC_COOP_OWNED_P2_PROGRESSION ? ARC_COOP_OWN_ALLOW
                                          : ARC_COOP_OWN_DENY;
        break;
    case ARC_COOP_CAT_UNKNOWN:
        /* Story boundary for unnamed categories (SA19-S1): no P2 permission
         * is inferred; do not implement an unknown operation by guessing. */
        v = ARC_COOP_OWN_DENY;
        break;
    default:
        v = ARC_COOP_OWN_DENY;
        break;
    }

    if (v == ARC_COOP_OWN_ALLOW)
        g->allows++;
    else if (v == ARC_COOP_OWN_TRANSFER_P1)
        g->transfers++;
    else {
        g->denies++;
        g->denied[cat]++;
    }
    return v;
}
