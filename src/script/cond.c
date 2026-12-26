/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SCR condition evaluator (ARC-05). See cond.h for the contract; every rule
 * below cites the §5.1 row it answers and names its inference where the spec
 * marks the effect UNVERIFIED. Fail-closed everywhere: absent state answers
 * FALSE, never a guessed branch (SA-06 §11). */
#include <stddef.h>

#include "script/cond.h"

void arc_cond_world_init(arc_cond_world *w)
{
    if (!w) { return; }
    w->coverage = 0;
    w->hour = 0;
    w->monstergen_disabled = 0;
    w->rewield_pass = 0;
    w->sector_blocked = 0;
    w->object_count = 0;
    for (int i = 0; i < ARC_COND_MAX_OBJECTS; i++) {
        arc_cond_obj *o = &w->objects[i];
        o->handle = 0;
        o->flags = 0;
        o->gold = o->name_id = o->monster_type = o->reputation = 0;
        o->location_id = o->tile_x = o->tile_y = 0;
        o->followers = o->follower_cap = 0;
        o->wield_proto = 0;
    }
}

arc_cond_obj *arc_cond_add_object(arc_cond_world *w, int32_t handle)
{
    if (!w || handle == 0) { return NULL; }
    for (int i = 0; i < w->object_count; i++) {
        if (w->objects[i].handle == handle) { return &w->objects[i]; }
    }
    if (w->object_count >= ARC_COND_MAX_OBJECTS) { return NULL; }
    arc_cond_obj *o = &w->objects[w->object_count++];
    o->handle = handle;
    o->flags = 0;
    o->gold = o->name_id = o->monster_type = o->reputation = 0;
    o->location_id = o->tile_x = o->tile_y = 0;
    o->followers = o->follower_cap = 0;
    o->wield_proto = 0;
    for (int i = 0; i < ARC_COND_SET_SMALL;  i++) { o->bless[i] = o->curse[i] = 0; }
    for (int i = 0; i < ARC_COND_SET_SPELL; i++) { o->spells[i] = o->known[i] = 0; }
    for (int i = 0; i < ARC_COND_SET_ITEM;  i++) { o->items[i] = 0; }
    for (int i = 0; i < ARC_COND_SET_COLL;  i++) { o->colleges[i] = 0; }
    for (int i = 0; i < ARC_COND_SET_LOS;   i++) { o->sees[i] = o->hears[i] = 0; }
    return o;
}

static const arc_cond_obj *find_obj(const arc_cond_world *w, int32_t handle)
{
    if (!w || handle == 0) { return NULL; }
    for (int i = 0; i < w->object_count; i++) {
        if (w->objects[i].handle == handle) { return &w->objects[i]; }
    }
    return NULL;
}

/* Set membership: exact id match; id 0 is "no entry" and never matches (a
 * zero operand reads as "absent", fail-closed). */
static int in_set(const int32_t *set, int n, int32_t id)
{
    if (id == 0) { return 0; }
    for (int i = 0; i < n; i++) { if (set[i] == id) { return 1; } }
    return 0;
}

/* Second object operand for the two-object conditions (28/29/34). Census rows
 * mark slot 0 F / 1.. V, so the partner usually arrives as a raw handle in an
 * SVT value slot (tags 0..6); an SFO-only tag (7..23, above the SVT range) is
 * honoured as a focus selector. Both paths resolve to a handle — the world
 * table then decides. */
static int32_t other_obj(const arc_vm_call *call, int slot)
{
    if (!call || slot < 0 || slot >= ARC_SCR_NOPERANDS) { return 0; }
    if (call->ops->type[slot] > SVT_PC_FLAG) { return arc_vm_focus(call, slot); }
    return arc_vm_value(call, slot);
}

/* ARC-19 (review P1): per-object conditions split into the LIVE subset —
 * fields a real host snapshot truthfully carries (the documented ObjectFlags
 * mapping: Invisible/Shrunk/Invulnerable/SwitchedOff, live HP dead/following,
 * carried .pro items, gold, tiles) — and the EXTRA subset reading fields no
 * live host fills yet (bless/curse sets, names, monster types, wielding,
 * reputation, LOS/hearing, spell influence, dialog/combat/open state, ...).
 * EXTRA conditions require ARC_CWC_OBJ_EXTRA so a live world (condlive)
 * leaves them UNANSWERED instead of authorizing a false from zeroed slots. */
static int cond_needs_obj_extra(int32_t sct)
{
    switch (sct) {
    /* ARC-19 review: DEAD (live HP) and ITEM (PC pack instances) are only
     * tracked for the PARTY - spawn objects carry neither, so the live
     * world leaves these UNANSWERED (party hooks answer them first). */
    case SCT_OBJ_IS_DEAD:
    case SCT_OBJ_HAS_ITEM_NAMED:
    /* following (like dead/items) is party-tracked state only - spawns
     * carry no following flag, so the live world leaves it UNANSWERED. */
    case SCT_IS_FOLLOWING_PC:
    /* status flags (Invisible/Shrunk/Invulnerable/SwitchedOff) are only
     * real for SPAWN objects (live ObjectFlags); the party carries none of
     * them in the live source, and coverage is world-global - so these stay
     * UNANSWERED until a host tracks flags for EVERY registered object. */
    case SCT_OBJ_IS_INVISIBLE:
    case SCT_OBJ_IS_SHRUNK:
    case SCT_OBJ_IS_INVULNERABLE:
    case SCT_OBJ_IS_SWITCHED_OFF:
    case SCT_OBJ_MET_PC_BEFORE:
    case SCT_OBJ_HAS_BAD_ASSOCIATES:
    case SCT_OBJ_IS_POLYMORPHED:
    case SCT_OBJ_HAS_BODY_SPELL:
    case SCT_OBJ_HAS_MIRROR_IMAGE:
    case SCT_OBJ_HAS_BLESS:
    case SCT_OBJ_HAS_CURSE:
    case SCT_OBJ_IS_MONSTER_OF_TYPE:
    case SCT_OBJ_IS_NAMED:
    case SCT_OBJ_IS_WIELDING_ITEM:
    case SCT_OBJ_HAS_MAX_FOLLOWERS:
    case SCT_OBJ_CAN_OPEN_CONTAINER:
    case SCT_OBJ_HAS_SURRENDERED:
    case SCT_OBJ_IS_IN_DIALOG:
    case SCT_OBJ_IS_IN_COMBAT:
    case SCT_OBJ_CAN_SEE_OBJ:
    case SCT_OBJ_CAN_HEAR_OBJ:
    case SCT_OBJ_IS_AT_LOCATION:
    case SCT_OBJ_HAS_REPUTATION:
    case SCT_OBJ_IS_INFLUENCED_BY_SPELL:
    case SCT_OBJ_IS_OPEN:
    case SCT_OBJ_IS_ANIMAL:
    case SCT_OBJ_IS_UNDEAD:
    case SCT_OBJ_JILTED:
    case SCT_OBJ_IS_BUSTED:
    case SCT_CAN_OPEN_PORTAL:
    case SCT_IDENTIFIED:
    case SCT_KNOWS_SPELL:
    case SCT_MASTERED_SPELL_COLLEGE:
    case SCT_PROWLING:
    case SCT_WAITING_FOR_LEADER:
        return 1;
    default:
        return 0;
    }
}

int arc_cond_eval(const arc_vm_call *call, const arc_cond_world *w, int *out)
{
    if (!call || !out || call->is_action) { return 0; }
    int32_t op = call->opcode;
    if (op < 0 || op >= SCT_COUNT) { return 0; }   /* unknown: caller's path  */

    /* Quest-store-owned opcodes: single authority is SA-14 (campaign tries it
     * first); this evaluator never duplicates quest state. */
    if (op == SCT_PC_QUEST_STATE || op == SCT_GLOBAL_QUEST_STATE ||
        op == SCT_RUMOR_KNOWN   || op == SCT_RUMOR_QUELLED) {
        return 0;
    }

    /* Coverage gate (ARC-05): only answer from state groups the builder
     * marked as truthfully filled; anything else stays unanswered (0) so the
     * caller keeps its fail-closed chain — no FALSE invented from missing
     * data, no fabricated positions. */
    {
        unsigned need;
        switch (op) {
        case SCT_TRUE: case SCT_EQ: case SCT_LE:
        case SCT_LOCAL_FLAG: case SCT_GLOBAL_FLAG:
            need = 0;                                    /* host scopes only */
            break;
        case SCT_DAYTIME:                   need = ARC_CWC_TIME;      break;
        case SCT_HAS_GOLD:                  need = ARC_CWC_GOLD;      break;
        case SCT_SECTOR_IS_BLOCKED:         need = ARC_CWC_SECTORS;   break;
        case SCT_MONSTERGEN_DISABLED:
        case SCT_ITEMS_ARE_BEING_REWIELDED: need = ARC_CWC_WORLD;     break;
        case SCT_OBJ_WITHIN_RANGE:
            need = ARC_CWC_OBJECTS | ARC_CWC_POSITIONS;               break;
        default:
            need = ARC_CWC_OBJECTS;                       /* per-object state */
            if (cond_needs_obj_extra(op)) { need |= ARC_CWC_OBJ_EXTRA; }
            break;
            break;
        }
        if (need != 0 && (!w || (w->coverage & need) != need)) { return 0; }
    }

    int32_t v1 = arc_vm_value(call, 1);
    const arc_cond_obj *o = NULL;

    switch (op) {
    case SCT_TRUE:
        *out = 1;
        return 1;

    case SCT_DAYTIME:
        /* Inference (aligned with the engine daytime hook): 06:00..19:59. */
        *out = (w && w->hour >= 6 && w->hour < 20) ? 1 : 0;
        return 1;

    case SCT_LOCAL_FLAG:
    case SCT_GLOBAL_FLAG: {
        /* Firm in the VM; direct hosts land here. Index is the raw word
         * (ARC_OPK_INDEX), scope state via the host callbacks on call->vm.
         * Missing getter = state unavailable -> UNRESOLVED (0), not FALSE. */
        const arc_vm_host *h = call->vm ? call->vm->host : NULL;
        if (!h) { return 0; }
        int32_t idx = call->ops->value[0];
        if (op == SCT_LOCAL_FLAG) {
            if (!h->get_local_flag) { return 0; }
            *out = h->get_local_flag(h->user, idx) ? 1 : 0;
        } else {
            if (!h->get_global_flag) { return 0; }
            *out = h->get_global_flag(h->user, idx) ? 1 : 0;
        }
        return 1;
    }

    case SCT_EQ:
    case SCT_LE:
        *out = (op == SCT_EQ)
            ? (arc_vm_value(call, 0) == arc_vm_value(call, 1))
            : (arc_vm_value(call, 0) <= arc_vm_value(call, 1));
        return 1;

    case SCT_HAS_GOLD:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && o->gold >= v1) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_BLESS:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && in_set(o->bless, ARC_COND_SET_SMALL, v1)) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_CURSE:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && in_set(o->curse, ARC_COND_SET_SMALL, v1)) ? 1 : 0;
        return 1;

    case SCT_OBJ_MET_PC_BEFORE:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_MET_PC)) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_BAD_ASSOCIATES:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_BAD_ASSOCIATES)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_POLYMORPHED:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_POLYMORPHED)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_SHRUNK:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_SHRUNK)) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_BODY_SPELL:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_BODY_SPELL)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_INVISIBLE:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_INVISIBLE)) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_MIRROR_IMAGE:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_MIRROR_IMAGE)) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_ITEM_NAMED:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && in_set(o->items, ARC_COND_SET_ITEM, v1)) ? 1 : 0;
        return 1;

    case SCT_IS_FOLLOWING_PC:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_FOLLOWING_PC)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_MONSTER_OF_TYPE:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && o->monster_type == v1 && v1 != 0) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_NAMED:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && o->name_id == v1 && v1 != 0) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_WIELDING_ITEM:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && o->wield_proto == v1 && v1 != 0) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_DEAD:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_DEAD)) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_MAX_FOLLOWERS:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && o->follower_cap > 0 && o->followers >= o->follower_cap) ? 1 : 0;
        return 1;

    case SCT_OBJ_CAN_OPEN_CONTAINER:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_CAN_OPEN_CONT)) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_SURRENDERED:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_SURRENDERED)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_IN_DIALOG:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_IN_DIALOG)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_SWITCHED_OFF:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_SWITCHED_OFF)) ? 1 : 0;
        return 1;

    case SCT_OBJ_CAN_SEE_OBJ:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && in_set(o->sees, ARC_COND_SET_LOS, other_obj(call, 1))) ? 1 : 0;
        return 1;

    case SCT_OBJ_CAN_HEAR_OBJ:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && in_set(o->hears, ARC_COND_SET_LOS, other_obj(call, 1))) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_INVULNERABLE:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_INVULNERABLE)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_IN_COMBAT:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_IN_COMBAT)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_AT_LOCATION:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && o->location_id == v1 && v1 != 0) ? 1 : 0;
        return 1;

    case SCT_OBJ_HAS_REPUTATION:
        /* Inference: the operand names one reputation id/level the object
         * carries; equality, no ordering guess. */
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && o->reputation == v1 && v1 != 0) ? 1 : 0;
        return 1;

    case SCT_OBJ_WITHIN_RANGE: {
        o = find_obj(w, arc_vm_focus(call, 0));
        const arc_cond_obj *p = find_obj(w, other_obj(call, 1));
        int32_t r = arc_vm_value(call, 2);
        if (!o || !p || r < 0) { *out = 0; return 1; }
        int64_t dx = (int64_t)o->tile_x - p->tile_x;
        int64_t dy = (int64_t)o->tile_y - p->tile_y;
        /* Overflow-safe: |dx| or |dy| beyond r already decides "out of range"
         * ( Chebyshev lower bound), so the squares below stay < 2^62. */
        int64_t adx = (dx < 0) ? -dx : dx;
        int64_t ady = (dy < 0) ? -dy : dy;
        if (adx > (int64_t)r || ady > (int64_t)r) { *out = 0; return 1; }
        *out = (dx * dx + dy * dy <= (int64_t)r * (int64_t)r) ? 1 : 0;
        return 1;
    }

    case SCT_OBJ_IS_INFLUENCED_BY_SPELL:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && in_set(o->spells, ARC_COND_SET_SPELL, v1)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_OPEN:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_OPEN)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_ANIMAL:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_ANIMAL)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_UNDEAD:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_UNDEAD)) ? 1 : 0;
        return 1;

    case SCT_OBJ_JILTED:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_JILTED)) ? 1 : 0;
        return 1;

    case SCT_OBJ_IS_BUSTED:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_BUSTED)) ? 1 : 0;
        return 1;

    case SCT_CAN_OPEN_PORTAL:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_CAN_OPEN_PORTAL)) ? 1 : 0;
        return 1;

    case SCT_SECTOR_IS_BLOCKED: {
        int32_t idx = call->ops->value[0];
        *out = (w && idx >= 0 && idx < ARC_COND_MAX_SECTORS &&
                (w->sector_blocked & (1u << idx))) ? 1 : 0;
        return 1;
    }

    case SCT_MONSTERGEN_DISABLED:
        *out = (w && w->monstergen_disabled) ? 1 : 0;
        return 1;

    case SCT_IDENTIFIED:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_IDENTIFIED)) ? 1 : 0;
        return 1;

    case SCT_KNOWS_SPELL:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && in_set(o->known, ARC_COND_SET_SPELL, v1)) ? 1 : 0;
        return 1;

    case SCT_MASTERED_SPELL_COLLEGE:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && in_set(o->colleges, ARC_COND_SET_COLL, v1)) ? 1 : 0;
        return 1;

    case SCT_ITEMS_ARE_BEING_REWIELDED:
        *out = (w && w->rewield_pass) ? 1 : 0;
        return 1;

    case SCT_PROWLING:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_PROWLING)) ? 1 : 0;
        return 1;

    case SCT_WAITING_FOR_LEADER:
        o = find_obj(w, arc_vm_focus(call, 0));
        *out = (o && (o->flags & ARC_COF_WAITING_LEADER)) ? 1 : 0;
        return 1;

    default:
        /* Unreachable: every SCT in 0..52 except the quest-owned four is
         * cased above; stay fail-closed if the enum ever grows. */
        return 0;
    }
}
