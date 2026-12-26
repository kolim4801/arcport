/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-15 item / inventory core rules — see inventory.h. Pure, integer-only,
 * libc only; never aborts (bounds/overflow checks + ARC_INV_* codes). */
#include "game/inventory.h"

#include <stdlib.h>
#include <string.h>

/* One stored object. Handles are index+1 into the pool; freed slots are kept
 * (alive = 0) so a handle never dangles. Collections hold child handles, not
 * pointers, so they survive the pool's realloc. */
typedef struct {
    int      alive;
    int      is_prototype;
    uint32_t object_type;
    int32_t  proto;         /* template handle (0 = none), §4.3 inheritance   */
    int32_t  parent;        /* owner handle (0 = free/dropped object)         */
    int32_t  location;      /* pack cell (>=0) or ARC_INV_EQUIP(slot) (<0)    */
    int32_t  quantity;      /* >= 1                                            */
    uint32_t flags;         /* ARC_IF_*                                        */
    uint32_t present;       /* which inheritable fields are set on THIS object */
    int32_t  weight, base_worth, magic_worth, charges;
    int32_t  gold;          /* gold-on-hand scalar (INV-GOLD)                  */
    int32_t  strength;      /* for the default capacity curve (INV-WEIGHT)     */
    uint32_t uid;           /* ARC-01: unique persistent instance id (0=none)  */
    int32_t  pro_id;        /* ARC-01: .pro data id (ARC_INV_PRO_NONE = unset) */
    int32_t  free_next;     /* free-list link (raw index+1) while retired      */
    uint32_t hgen;          /* generation encoded into handles (stale reject)  */
    int32_t *items;         /* contained-item collection (§3)                  */
    size_t   item_count, item_cap;
    uint8_t *raw;           /* verbatim-preserved unknown bytes (§12)          */
    size_t   raw_len;
} obj_t;

/* Inheritable-field presence bits (internal; NOT an on-disk layout — the real
 * (objectType,bit) map is INV-FIELDS -> B-078). */
enum {
    P_WEIGHT      = 1u << 0,
    P_BASE_WORTH  = 1u << 1,
    P_MAGIC_WORTH = 1u << 2,
    P_CHARGES     = 1u << 3,
    P_FLAGS       = 1u << 4,
    P_STRENGTH    = 1u << 5,
};

struct arc_inv_world {
    obj_t        *pool;
    size_t        count, cap;
    arc_inv_rules rules;
    unsigned long gen;       /* bumped on every mutation (weight-cache key)     */
    uint32_t      next_uid;  /* ARC-01: uid sequence (never reuses an id)       */
    int32_t       free_head; /* retired-slot free list (index+1; 0 = empty)     */
    /* one-slot memo for carried_weight (§13: recompute only on change)         */
    int32_t       wcache_holder;
    unsigned long wcache_gen;
    int64_t       wcache_val;
};

const char *arc_inv_strerror(int code) {
    switch (code) {
        case ARC_INV_OK:        return "ok";
        case ARC_INV_EINVAL:    return "invalid argument";
        case ARC_INV_ERANGE:    return "bad handle / overflow / out of range";
        case ARC_INV_ENOMEM:    return "out of memory";
        case ARC_INV_EFULL:     return "pool or collection full";
        case ARC_INV_ETYPE:     return "type illegal for operation";
        case ARC_INV_ESTATE:    return "illegal state";
        case ARC_INV_ENOTFOUND: return "item not in holder";
        default:                return "unknown error";
    }
}

/* ---- default rules (§5/§6/§7; every value UNVERIFIED pending B-078) -------- */
int arc_inv_default_stackable(void *user, uint32_t t) {
    (void)user;
    return t == ARC_ITEM_AMMO || t == ARC_ITEM_GOLD;   /* INV-STACK             */
}
int32_t arc_inv_default_capacity(void *user, int32_t strength) {
    (void)user;
    if (strength < 0) strength = 0;
    /* PLACEHOLDER linear curve (INV-WEIGHT): capacity = STR * per-STR, saturating. */
    if (strength > INT32_MAX / ARC_INV_WEIGHT_PER_STR) return INT32_MAX;
    return strength * ARC_INV_WEIGHT_PER_STR;
}
int32_t arc_inv_default_equip_slot(void *user, uint32_t t) {
    (void)user;
    switch (t) {                         /* INV-EQUIP: only the firm wieldables  */
        case ARC_ITEM_WEAPON: return 0;
        case ARC_ITEM_ARMOR:  return 1;
        default:              return -1;
    }
}
int arc_inv_default_slot_accepts(void *user, int32_t slot, uint32_t t) {
    return arc_inv_default_equip_slot(user, t) == slot;   /* INV-EQUIP           */
}

int32_t arc_inv_arcanum_capacity(void *user, int32_t holder_strength) {
    static const int32_t k_str_cap[] = {
        100, 200, 300, 400, 500, 650, 800, 1000, 1200, 1500,
        1800, 2200, 2600, 3100, 3600, 4200, 4800, 5600, 6400, 8000
    };
    (void)user;
    if (holder_strength <= 0) return 0;
    if (holder_strength <= 20) return k_str_cap[holder_strength - 1];

    int64_t capacity = 8000 + ((int64_t)holder_strength - 20) * 800;
    return capacity > INT32_MAX ? INT32_MAX : (int32_t)capacity;
}

static int rules_stackable(const arc_inv_world *w, uint32_t t) {
    if (w->rules.stackable) return w->rules.stackable(w->rules.user, t) != 0;
    return arc_inv_default_stackable(w->rules.user, t);
}
static int32_t rules_capacity(const arc_inv_world *w, int32_t strength) {
    if (w->rules.carry_capacity)
        return w->rules.carry_capacity(w->rules.user, strength);
    return arc_inv_default_capacity(w->rules.user, strength);
}
static int rules_slot_accepts(const arc_inv_world *w, int32_t slot, uint32_t t) {
    if (w->rules.slot_accepts)
        return w->rules.slot_accepts(w->rules.user, slot, t) != 0;
    return arc_inv_default_slot_accepts(w->rules.user, slot, t);
}
static int32_t rules_equip_slots(const arc_inv_world *w) {
    int32_t n = w->rules.equip_slots;
    return (n > 0) ? n : ARC_INV_EQUIP_SLOTS;
}
static int32_t rules_stack_cap(const arc_inv_world *w) {
    int32_t c = w->rules.stack_cap;
    return (c > 0) ? c : ARC_INV_STACK_CAP;
}

/* ---- pool helpers --------------------------------------------------------- */
/* gate round-16 — GENERATION HANDLES: handles encode (generation<<20)|slot
 * index+1. Recycling a slot bumps its generation, so every handle from the
 * slot's previous life fails validation below and can never alias the new
 * object — setters, transfers and destroys with a stale (already-destroyed)
 * handle are rejected instead of mutating a foreign object. Slots < 2^20,
 * 4096 generation cycles per slot (int32-positive). */
#define ARC_H_GEN_SHIFT 20
#define ARC_H_IDX_MASK  0xFFFFFu

static obj_t *get(const arc_inv_world *w, int32_t h) {
    if (!w || h <= 0) return NULL;
    uint32_t raw = (uint32_t)h;
    uint32_t idx1 = raw & ARC_H_IDX_MASK;          /* slot index + 1         */
    if (idx1 == 0 || (size_t)idx1 > w->count) return NULL;
    obj_t *o = &w->pool[(size_t)idx1 - 1];
    if (!o->alive) return NULL;
    if ((raw >> ARC_H_GEN_SHIFT) != o->hgen) return NULL;   /* stale handle  */
    return o;
}

arc_inv_world *arc_inv_world_create(void) {
    arc_inv_world *w = calloc(1, sizeof *w);
    return w;    /* NULL on OOM; callers tolerate it                            */
}

void arc_inv_world_destroy(arc_inv_world *w) {
    if (!w) return;
    for (size_t i = 0; i < w->count; i++) {
        free(w->pool[i].items);
        free(w->pool[i].raw);
    }
    free(w->pool);
    free(w);
}

void arc_inv_world_set_rules(arc_inv_world *w, const arc_inv_rules *r) {
    if (!w) return;
    if (r) w->rules = *r;
    else   memset(&w->rules, 0, sizeof w->rules);
}

/* Grow the pool and hand out a live slot WITHOUT a uid (restore path stamps
 * the persisted uid itself). Shared by arc_inv_new and instantiate_record.
 * gate round-5: RETIRED slots are reused via the intrusive free list — a
 * destroy/alloc churn (e.g. re-opening containers) must not grow the pool
 * forever. Handles are world-internal indices; all persistent identity is
 * carried by the never-reused uids, so recycling a destroyed object's slot
 * cannot alias a live identity. */
static int alloc_slot(arc_inv_world *w, int32_t *out_handle) {
    if (!w || !out_handle) return ARC_INV_EINVAL;
    size_t idx;
    uint32_t hg = 0;
    if (w->free_head != 0) {
        idx = (size_t)(w->free_head & ARC_H_IDX_MASK) - 1;
        w->free_head = w->pool[idx].free_next;
        hg = w->pool[idx].hgen + 1;       /* new life: new generation        */
    } else {
        if (w->count == w->cap) {
            size_t nc = w->cap ? w->cap * 2 : 16;
            if (nc < w->cap) return ARC_INV_EFULL;             /* size_t wrap   */
            if (nc > (size_t)ARC_H_IDX_MASK) return ARC_INV_EFULL; /* idx space */
            obj_t *np = realloc(w->pool, nc * sizeof *np);
            if (!np) return ARC_INV_ENOMEM;
            w->pool = np;
            w->cap = nc;
        }
        idx = w->count;
        w->count++;
    }
    obj_t *o = &w->pool[idx];
    memset(o, 0, sizeof *o);
    o->alive = 1;
    o->quantity = 1;
    o->pro_id = ARC_INV_PRO_NONE;
    o->hgen = hg;
    *out_handle = (int32_t)((hg << ARC_H_GEN_SHIFT) | (uint32_t)(idx + 1));
    w->gen++;
    return ARC_INV_OK;
}

/* Fresh uid from the never-reuse sequence (guards shared by every caller). */
static int alloc_uid(arc_inv_world *w, uint32_t *out_uid) {
    /* ARC-01: unique persistent instance id. 0 = "no uid"; the sequence never
     * reuses an id (arc_inv_destroy retires the slot AND its uid). A wrapped
     * counter (next_uid == 0 with LIVE objects present) exhausts the id
     * space. gate-4: retired-only slots do NOT exhaust — a world whose live
     * objects were all destroyed (e.g. after a rolled-back load) has no id
     * left to collide with, so the sequence may restart at 1. */
    if (w->next_uid == 0) {
        /* live = a LIVE object with a real uid (uid 0 is reserved "no uid";
         * a just-allocated slot from alloc_slot is uid-less mid-allocation
         * and must not read as an id-space collision). */
        int live = 0;
        for (size_t i = 0; i < w->count; i++) {
            if (w->pool[i].alive && w->pool[i].uid != 0) { live = 1; break; }
        }
        if (!live) w->next_uid = 1;
        else return ARC_INV_EFULL;
    }
    /* gate-3 finding 3: UINT32_MAX is the codec's reserved sentinel — the
     * allocator stops BEFORE it, so a live uid can always round-trip. */
    if (w->next_uid == UINT32_MAX) return ARC_INV_EFULL;
    *out_uid = w->next_uid++;
    return ARC_INV_OK;
}

int arc_inv_new(arc_inv_world *w, uint32_t object_type, int is_prototype,
                int32_t *out_handle) {
    if (!w || !out_handle) return ARC_INV_EINVAL;
    /* gate P2 fix: secure the uid BEFORE the slot. On an exhausted sequence
     * (EFULL) no slot is touched, so repeated failed attempts can never
     * grow the pool with retired slots. A slot failure after a drawn uid
     * burns that uid (never reused) — safe and rare (OOM only). */
    uint32_t uid = 0;
    int rc = alloc_uid(w, &uid);
    if (rc != ARC_INV_OK) return rc;
    int32_t h = 0;
    rc = alloc_slot(w, &h);
    if (rc != ARC_INV_OK) return rc;
    obj_t *o = get(w, h);
    o->is_prototype = is_prototype ? 1 : 0;
    o->object_type = object_type;
    o->uid = uid;
    *out_handle = h;
    return ARC_INV_OK;
}

/* ---- field setters -------------------------------------------------------- */
static int set_field(arc_inv_world *w, int32_t h, uint32_t bit, int32_t *slot,
                     int32_t val) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    *slot = val;
    o->present |= bit;
    w->gen++;
    return ARC_INV_OK;
}
int arc_inv_set_weight(arc_inv_world *w, int32_t h, int32_t v) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    return set_field(w, h, P_WEIGHT, &o->weight, v);
}
int arc_inv_set_base_worth(arc_inv_world *w, int32_t h, int32_t v) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    return set_field(w, h, P_BASE_WORTH, &o->base_worth, v);
}
int arc_inv_set_magic_worth(arc_inv_world *w, int32_t h, int32_t v) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    return set_field(w, h, P_MAGIC_WORTH, &o->magic_worth, v);
}
int arc_inv_set_charges(arc_inv_world *w, int32_t h, int32_t v) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    return set_field(w, h, P_CHARGES, &o->charges, v);
}
int arc_inv_set_proto(arc_inv_world *w, int32_t h, int32_t proto) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    /* gate round-9: proto links may only target LIVE PROTOTYPES — a link to
     * a recyclable non-prototype slot could alias a future object after
     * slot reuse. */
    if (proto != 0) {
        obj_t *P = get(w, proto);
        if (!P) return ARC_INV_ERANGE;
        if (!P->is_prototype) return ARC_INV_EINVAL;
    }
    if (proto == h) return ARC_INV_EINVAL;                     /* self-loop     */
    o->proto = proto;
    w->gen++;
    return ARC_INV_OK;
}
int arc_inv_set_flags(arc_inv_world *w, int32_t h, uint32_t flags) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    o->flags = flags;
    o->present |= P_FLAGS;
    w->gen++;
    return ARC_INV_OK;
}
int arc_inv_set_strength(arc_inv_world *w, int32_t h, int32_t s) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    o->strength = s;
    o->present |= P_STRENGTH;
    w->gen++;
    return ARC_INV_OK;
}
int arc_inv_set_raw(arc_inv_world *w, int32_t h, const uint8_t *raw, size_t len) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    if (len && !raw) return ARC_INV_EINVAL;
    if (len > (size_t)INT32_MAX) return ARC_INV_ERANGE;    /* keep pack sizeable */
    uint8_t *nr = NULL;
    if (len) {
        nr = malloc(len);
        if (!nr) return ARC_INV_ENOMEM;
        memcpy(nr, raw, len);
    }
    free(o->raw);
    o->raw = nr;
    o->raw_len = len;
    w->gen++;
    return ARC_INV_OK;
}

/* ---- field getters (resolve prototype inheritance, §4.3) ------------------ */
/* Walk the proto chain (bounded) for the first object with `bit` present. */
static const obj_t *resolve(const arc_inv_world *w, int32_t h, uint32_t bit) {
    const obj_t *o = get(w, h);
    for (int d = 0; o && d < ARC_INV_MAX_PROTO_DEPTH; d++) {
        if (o->present & bit) return o;
        if (o->proto == 0) break;
        o = get(w, o->proto);
    }
    return NULL;
}
int arc_inv_is_valid(const arc_inv_world *w, int32_t h) { return get(w, h) != NULL; }
int arc_inv_is_prototype(const arc_inv_world *w, int32_t h) {
    const obj_t *o = get(w, h); return o ? o->is_prototype : 0;
}
uint32_t arc_inv_object_type(const arc_inv_world *w, int32_t h) {
    const obj_t *o = get(w, h); return o ? o->object_type : 0;
}
int32_t arc_inv_weight(const arc_inv_world *w, int32_t h) {
    const obj_t *o = resolve(w, h, P_WEIGHT); return o ? o->weight : 0;
}
int32_t arc_inv_base_worth(const arc_inv_world *w, int32_t h) {
    const obj_t *o = resolve(w, h, P_BASE_WORTH); return o ? o->base_worth : 0;
}
int32_t arc_inv_magic_worth(const arc_inv_world *w, int32_t h) {
    const obj_t *o = resolve(w, h, P_MAGIC_WORTH); return o ? o->magic_worth : 0;
}
int32_t arc_inv_charges(const arc_inv_world *w, int32_t h) {
    const obj_t *o = resolve(w, h, P_CHARGES); return o ? o->charges : 0;
}
uint32_t arc_inv_flags(const arc_inv_world *w, int32_t h) {
    const obj_t *o = resolve(w, h, P_FLAGS); return o ? o->flags : 0;
}
int32_t arc_inv_quantity(const arc_inv_world *w, int32_t h) {
    const obj_t *o = get(w, h); return o ? o->quantity : 0;
}
int32_t arc_inv_parent(const arc_inv_world *w, int32_t h) {
    const obj_t *o = get(w, h); return o ? o->parent : 0;
}
int32_t arc_inv_location(const arc_inv_world *w, int32_t h) {
    const obj_t *o = get(w, h); return o ? o->location : 0;
}
const uint8_t *arc_inv_raw(const arc_inv_world *w, int32_t h, size_t *len_out) {
    const obj_t *o = get(w, h);
    if (len_out) *len_out = o ? o->raw_len : 0;
    return o ? o->raw : NULL;
}

/* ---- collection membership (§3) ------------------------------------------ */
static int coll_add(obj_t *holder, int32_t item) {
    if (holder->item_count == holder->item_cap) {
        size_t nc = holder->item_cap ? holder->item_cap * 2 : 8;
        if (nc < holder->item_cap) return ARC_INV_EFULL;
        if (nc > (size_t)INT32_MAX) return ARC_INV_EFULL;
        int32_t *ni = realloc(holder->items, nc * sizeof *ni);
        if (!ni) return ARC_INV_ENOMEM;
        holder->items = ni;
        holder->item_cap = nc;
    }
    holder->items[holder->item_count++] = item;
    return ARC_INV_OK;
}
static void coll_del(obj_t *holder, int32_t item) {
    for (size_t i = 0; i < holder->item_count; i++) {
        if (holder->items[i] == item) {
            memmove(&holder->items[i], &holder->items[i + 1],
                    (holder->item_count - i - 1) * sizeof holder->items[0]);
            holder->item_count--;
            return;
        }
    }
}

int arc_inv_insert(arc_inv_world *w, int32_t holder, int32_t item,
                   int32_t location) {
    obj_t *H = get(w, holder), *I = get(w, item);
    if (!H || !I) return ARC_INV_ERANGE;
    if (holder == item) return ARC_INV_EINVAL;
    if (H->is_prototype || I->is_prototype) return ARC_INV_ETYPE;  /* §4.3     */
    if (I->parent != 0) return ARC_INV_ESTATE;      /* remove/transfer first    */
    if (arc_inv_loc_is_equip(location)) {
        int32_t slot = arc_inv_loc_slot(location);
        if (slot < 0 || slot >= rules_equip_slots(w)) return ARC_INV_ERANGE;
        if (!rules_slot_accepts(w, slot, I->object_type)) return ARC_INV_ETYPE;
        if (arc_inv_wielded_in(w, holder, slot)) return ARC_INV_ESTATE;
    }
    int rc = coll_add(H, item);
    if (rc != ARC_INV_OK) return rc;
    I->parent = holder;
    I->location = location;
    w->gen++;
    return ARC_INV_OK;
}

/* ---- ARC-01 (audit #7): persistent u32 instance identity + .pro foundation ---
 * An item's identity is its uid — unique per world, never reused, preserved by
 * arc_inv_pack/unpack. Ownership and equality compare uids/handles, never
 * display-name strings. */
uint32_t arc_inv_uid(const arc_inv_world *w, int32_t h) {
    const obj_t *o = get(w, h);
    return o ? o->uid : 0;
}
int32_t arc_inv_find_uid(const arc_inv_world *w, uint32_t uid) {
    if (!w || uid == 0) return 0;
    for (size_t i = 0; i < w->count; i++)
        if (w->pool[i].alive && w->pool[i].uid == uid)
            /* gate round-18: encode the generation bits — a raw index handle
             * would be rejected by get() once the slot is recycled. */
            return (int32_t)((w->pool[i].hgen << ARC_H_GEN_SHIFT) | (uint32_t)(i + 1));
    return 0;
}
int arc_inv_set_pro_id(arc_inv_world *w, int32_t h, int32_t pro_id) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    o->pro_id = pro_id;
    w->gen++;
    return ARC_INV_OK;
}
int32_t arc_inv_pro_id(const arc_inv_world *w, int32_t h) {
    const obj_t *o = get(w, h);
    int depth = 0;
    while (o) {
        if (o->pro_id != ARC_INV_PRO_NONE) return o->pro_id;
        if (o->proto == 0 || ++depth > ARC_INV_MAX_PROTO_DEPTH) break;
        o = get(w, o->proto);
    }
    return ARC_INV_PRO_NONE;
}
int arc_inv_holder_has_pro(const arc_inv_world *w, int32_t holder, int32_t pro_id) {
    if (!w || pro_id == ARC_INV_PRO_NONE) return 0;
    for (size_t i = 0; i < arc_inv_collection_count(w, holder); i++)
        if (arc_inv_pro_id(w, arc_inv_collection_at(w, holder, i)) == pro_id)
            return 1;
    return 0;
}

/* ---- ARC-01 (audit #7): TransferItem WITH SOURCE + destination cap ----------
 * Atomic: every check runs before the first mutation, so a rejected transfer
 * (wrong source, full destination) changes NOTHING — the source item is never
 * consumed by a failed move (a full backpack must not eat ground items). */
int arc_inv_transfer_from(arc_inv_world *w, int32_t item, int32_t from_holder,
                          int32_t to_holder, int32_t location, size_t to_cap) {
    obj_t *I = get(w, item), *H = get(w, to_holder);
    if (!I || !H) return ARC_INV_ERANGE;
    if (from_holder != 0 && !get(w, from_holder)) return ARC_INV_ERANGE;
    if (item == to_holder) return ARC_INV_EINVAL;
    if (I->is_prototype || H->is_prototype) return ARC_INV_ETYPE;
    if (from_holder != 0 && get(w, from_holder)->is_prototype) return ARC_INV_ETYPE;
    /* a holder must never land inside its own subtree: walking `to_holder`'s
     * parent chain must not reach `item` (cycle guard, ARC-01 gate finding 4) */
    {
        const obj_t *A = H;
        size_t steps = 0;
        while (A) {
            if (A == I) return ARC_INV_EINVAL;      /* to_holder under item    */
            if (++steps > w->count + 1) break;      /* paranoia bound          */
            A = A->parent ? get(w, A->parent) : NULL;
        }
    }
    /* the source must actually own the item — never steal from a third party */
    if (I->parent != from_holder) return ARC_INV_ENOTFOUND;
    /* a full destination consumes nothing (same-holder re-slot is exempt) */
    if (to_cap > 0 && to_holder != from_holder &&
        H->item_count >= to_cap) return ARC_INV_EFULL;
    if (arc_inv_loc_is_equip(location)) {
        int32_t slot = arc_inv_loc_slot(location);
        if (slot < 0 || slot >= rules_equip_slots(w)) return ARC_INV_ERANGE;
        if (!rules_slot_accepts(w, slot, I->object_type)) return ARC_INV_ETYPE;
        /* gate-2 finding 4: the item being moved may already wield this very
         * slot (same-holder re-wield / slot reorder) — exclude ITSELF from
         * the occupancy check; another item's slot stays untouchable.        */
        int32_t occ = arc_inv_wielded_in(w, to_holder, slot);
        if (occ != 0 && occ != item) return ARC_INV_ESTATE;
    }
    if (I->parent == to_holder) {          /* already there: just re-slot      */
        I->location = location;
        w->gen++;
        return ARC_INV_OK;
    }
    obj_t *old = I->parent ? get(w, I->parent) : NULL;
    int rc = coll_add(H, item);
    if (rc != ARC_INV_OK) return rc;
    if (old) coll_del(old, item);
    I->parent = to_holder;
    I->location = location;
    w->gen++;
    return ARC_INV_OK;
}

int arc_inv_remove(arc_inv_world *w, int32_t item) {
    obj_t *I = get(w, item);
    if (!I) return ARC_INV_ERANGE;
    if (I->parent == 0) return ARC_INV_OK;           /* already free            */
    obj_t *H = get(w, I->parent);
    if (H) coll_del(H, item);
    I->parent = 0;
    I->location = 0;
    w->gen++;
    return ARC_INV_OK;
}

size_t arc_inv_collection_count(const arc_inv_world *w, int32_t holder) {
    const obj_t *H = get(w, holder); return H ? H->item_count : 0;
}
int32_t arc_inv_collection_at(const arc_inv_world *w, int32_t holder, size_t i) {
    const obj_t *H = get(w, holder);
    if (!H || i >= H->item_count) return 0;
    return H->items[i];
}

/* gate round-11: `recycle_proto` distinguishes the two destroy contexts.
 * Public destroys keep PROTOTYPE slots permanently retired (live instances
 * may still hold the handle; a recycled slot would alias a foreign object).
 * RESTORE-ROLLBACK destroys recycle prototype slots too: the rolled-back
 * objects never became live, so nothing can reference their handles —
 * without this, repeated failed loads of a prototype blob would grow the
 * pool unbounded. */
static int destroy_obj(arc_inv_world *w, int32_t h, int recycle_proto) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    if (o->item_count != 0) return ARC_INV_ESTATE;   /* empty it first          */
    if (o->parent != 0) {
        obj_t *H = get(w, o->parent);
        if (H) coll_del(H, h);
    }
    free(o->items);
    free(o->raw);
    if ((!o->is_prototype || recycle_proto) && o->hgen < 0x7FFu) {
        uint32_t hg = o->hgen;       /* preserved across memset for the next
                                        life's generation bump                */
        memset(o, 0, sizeof *o);     /* alive = 0; slot retired + free-listed   */
        o->hgen = hg;
        o->free_next = w->free_head;
        w->free_head = (int32_t)((uint32_t)h & ARC_H_IDX_MASK);  /* raw idx+1 */
    } else {
        memset(o, 0, sizeof *o);     /* alive = 0; prototype slot retired for
                                        good (handle must never alias)         */
    }
    w->gen++;
    return ARC_INV_OK;
}

int arc_inv_destroy(arc_inv_world *w, int32_t h) {
    return destroy_obj(w, h, 0);
}

/* ---- gold (§4.1) ---------------------------------------------------------- */
int arc_inv_adjust_gold(arc_inv_world *w, int32_t holder, int32_t delta,
                        int32_t *out_balance) {
    obj_t *o = get(w, holder);
    if (!o) return ARC_INV_ERANGE;
    int64_t sum = (int64_t)o->gold + (int64_t)delta;
    if (sum > INT32_MAX) return ARC_INV_ERANGE;      /* overflow: no change     */
    if (sum < 0) sum = 0;                            /* clamp: never negative   */
    o->gold = (int32_t)sum;
    if (out_balance) *out_balance = o->gold;
    w->gen++;
    return ARC_INV_OK;
}
int32_t arc_inv_gold(const arc_inv_world *w, int32_t holder) {
    const obj_t *o = get(w, holder); return o ? o->gold : 0;
}
int arc_inv_has_gold(const arc_inv_world *w, int32_t holder, int32_t amount) {
    const obj_t *o = get(w, holder);
    return o && o->gold >= amount;
}

/* ---- stacking (§5) -------------------------------------------------------- */
int arc_inv_is_stackable(const arc_inv_world *w, int32_t h) {
    const obj_t *o = get(w, h);
    return o ? rules_stackable(w, o->object_type) : 0;
}
int arc_inv_set_quantity(arc_inv_world *w, int32_t h, int32_t quantity) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    if (quantity < 1) return ARC_INV_ERANGE;
    if (!rules_stackable(w, o->object_type)) {
        if (quantity != 1) return ARC_INV_ETYPE;     /* non-stackable: implicit 1 */
    } else if (quantity > rules_stack_cap(w)) {
        return ARC_INV_ERANGE;
    }
    o->quantity = quantity;
    w->gen++;
    return ARC_INV_OK;
}
/* True if two objects are "identical" for stacking: same type/proto/fields/flags/raw. */
static int identical(const obj_t *a, const obj_t *b) {
    if (a->object_type != b->object_type || a->proto != b->proto ||
        a->flags != b->flags || a->present != b->present ||
        a->weight != b->weight || a->base_worth != b->base_worth ||
        a->magic_worth != b->magic_worth || a->charges != b->charges)
        return 0;
    if (a->raw_len != b->raw_len) return 0;
    if (a->raw_len != 0 && memcmp(a->raw, b->raw, a->raw_len) != 0) return 0;
    return 1;
}
int arc_inv_stack_split(arc_inv_world *w, int32_t item, int32_t amount,
                        int32_t *out_new) {
    obj_t *o = get(w, item);
    if (!o || !out_new) return o ? ARC_INV_EINVAL : ARC_INV_ERANGE;
    if (o->is_prototype) return ARC_INV_ETYPE;
    if (o->item_count != 0) return ARC_INV_ESTATE;
    if (!rules_stackable(w, o->object_type)) return ARC_INV_ETYPE;
    if (amount < 1 || amount >= o->quantity) return ARC_INV_ERANGE;
    int32_t nh;
    int rc = arc_inv_new(w, o->object_type, 0, &nh);
    if (rc != ARC_INV_OK) return rc;
    o = get(w, item);                 /* re-fetch: arc_inv_new may realloc pool */
    if (o->raw_len) {
        rc = arc_inv_set_raw(w, nh, o->raw, o->raw_len);
        if (rc != ARC_INV_OK) {
            arc_inv_destroy(w, nh);
            return rc;
        }
        o = get(w, item);
    }
    obj_t *n = get(w, nh);
    /* clone the stackable identity; the new object is free (no parent). */
    n->proto = o->proto;   n->flags = o->flags;   n->present = o->present;
    n->weight = o->weight; n->base_worth = o->base_worth;
    n->magic_worth = o->magic_worth; n->charges = o->charges;
    n->quantity = amount;
    o->quantity -= amount;
    *out_new = nh;
    w->gen++;
    return ARC_INV_OK;
}
int arc_inv_stack_merge(arc_inv_world *w, int32_t dst, int32_t src) {
    obj_t *D = get(w, dst), *S = get(w, src);
    if (!D || !S) return ARC_INV_ERANGE;
    if (dst == src) return ARC_INV_EINVAL;
    if (D->is_prototype || S->is_prototype) return ARC_INV_ETYPE;
    if (D->item_count != 0 || S->item_count != 0) return ARC_INV_ESTATE;
    if (!rules_stackable(w, D->object_type)) return ARC_INV_ETYPE;
    if (!identical(D, S)) return ARC_INV_ETYPE;
    int64_t q = (int64_t)D->quantity + (int64_t)S->quantity;
    if (q > rules_stack_cap(w)) return ARC_INV_ERANGE;   /* would exceed cap    */
    D->quantity = (int32_t)q;
    /* empty + destroy the source (detach from any holder first). */
    S->quantity = 0;
    arc_inv_remove(w, src);
    int rc = arc_inv_destroy(w, src);
    if (rc != ARC_INV_OK) return rc;
    w->gen++;
    return ARC_INV_OK;
}

/* ---- weight & encumbrance (§6/§13) ---------------------------------------- */
static int64_t recompute_weight(const arc_inv_world *w, const obj_t *H) {
    int64_t sum = 0;
    for (size_t i = 0; i < H->item_count; i++) {
        int32_t it = H->items[i];
        int64_t wq = (int64_t)arc_inv_weight(w, it) * (int64_t)arc_inv_quantity(w, it);
        sum += wq;
        if (sum > INT32_MAX) { sum = INT32_MAX; break; }     /* saturate        */
        if (sum < INT32_MIN) { sum = INT32_MIN; break; }
    }
    return sum;
}
static int64_t carried64(arc_inv_world *w, int32_t holder) {
    const obj_t *H = get(w, holder);
    if (!H) return 0;
    if (w->wcache_holder == holder && w->wcache_gen == w->gen)
        return w->wcache_val;                 /* §13: no recompute w/o a change */
    int64_t v = recompute_weight(w, H);
    w->wcache_holder = holder;
    w->wcache_gen = w->gen;
    w->wcache_val = v;
    return v;
}
int32_t arc_inv_carried_weight(arc_inv_world *w, int32_t holder) {
    return (int32_t)carried64(w, holder);
}
int arc_inv_encumbered(arc_inv_world *w, int32_t holder) {
    const obj_t *H = get(w, holder);
    if (!H) return 0;
    const obj_t *s = resolve(w, holder, P_STRENGTH);
    int32_t str = s ? s->strength : 0;
    return carried64(w, holder) > (int64_t)rules_capacity(w, str);
}

/* ---- equip / wield (§7) --------------------------------------------------- */
int arc_inv_wield(arc_inv_world *w, int32_t holder, int32_t item, int32_t slot) {
    obj_t *H = get(w, holder), *I = get(w, item);
    if (!H || !I) return ARC_INV_ERANGE;
    if (slot < 0 || slot >= rules_equip_slots(w)) return ARC_INV_ERANGE;
    if (I->parent != holder) return ARC_INV_ENOTFOUND;   /* must already hold it */
    if (!rules_slot_accepts(w, slot, I->object_type)) return ARC_INV_ETYPE;
    if (arc_inv_wielded_in(w, holder, slot)) return ARC_INV_ESTATE;  /* occupied */
    I->location = ARC_INV_EQUIP(slot);
    w->gen++;
    return ARC_INV_OK;
}
int arc_inv_unwield(arc_inv_world *w, int32_t item, int32_t cell) {
    obj_t *I = get(w, item);
    if (!I) return ARC_INV_ERANGE;
    if (cell < 0) return ARC_INV_ERANGE;             /* a pack cell is >= 0      */
    if (!arc_inv_loc_is_equip(I->location)) return ARC_INV_ESTATE;
    I->location = cell;
    w->gen++;
    return ARC_INV_OK;
}
int arc_inv_is_wielding(const arc_inv_world *w, int32_t holder, int32_t item) {
    const obj_t *I = get(w, item);
    return I && I->parent == holder && arc_inv_loc_is_equip(I->location);
}
int32_t arc_inv_wielded_in(const arc_inv_world *w, int32_t holder, int32_t slot) {
    const obj_t *H = get(w, holder);
    if (!H) return 0;
    for (size_t i = 0; i < H->item_count; i++) {
        const obj_t *I = get(w, H->items[i]);
        if (I && arc_inv_loc_is_equip(I->location) &&
            arc_inv_loc_slot(I->location) == slot)
            return H->items[i];
    }
    return 0;
}

int arc_inv_auto_equip(arc_inv_world *w, int32_t holder) {
    /* INV-AUTOEQUIP (§7.2 / §16 T-INV-10): a DOCUMENTED NO-OP until the
     * Rules\AutoEquip row format + "best item" metric are pinned (B-078). It
     * must NOT guess an auto-equip behaviour; manual arc_inv_wield still works. */
    (void)w;
    return get(w, holder) ? ARC_INV_OK : ARC_INV_ERANGE;
}

/* ---- TransferItem (§8.1) -------------------------------------------------- */
int arc_inv_transfer(arc_inv_world *w, int32_t item, int32_t to_holder,
                     int32_t location) {
    obj_t *I = get(w, item), *H = get(w, to_holder);
    if (!I || !H) return ARC_INV_ERANGE;
    if (item == to_holder) return ARC_INV_EINVAL;
    if (I->is_prototype || H->is_prototype) return ARC_INV_ETYPE;
    if (arc_inv_loc_is_equip(location)) {
        int32_t slot = arc_inv_loc_slot(location);
        if (slot < 0 || slot >= rules_equip_slots(w)) return ARC_INV_ERANGE;
        if (!rules_slot_accepts(w, slot, I->object_type)) return ARC_INV_ETYPE;
        if (arc_inv_wielded_in(w, to_holder, slot)) return ARC_INV_ESTATE;
    }
    if (I->parent == to_holder) {
        I->location = location;
        w->gen++;
        return ARC_INV_OK;
    }
    int rc = coll_add(H, item);
    if (rc != ARC_INV_OK) return rc;
    if (I->parent != 0) {
        obj_t *old = get(w, I->parent);
        if (old) coll_del(old, item);
    }
    I->parent = to_holder;
    I->location = location;
    w->gen++;
    return ARC_INV_OK;
}

/* ---- persistence round-trip (§12): a minimal LE mock codec ---------------- */
#define PACK_MAGIC   0x56494E41u    /* 'A','I','N','V' little-endian            */
#define PACK_VERSION 3u  /* v2: + uid + pro_id per record (ARC-01); v3: + world uid-sequence trailer (review P2: no uid reuse after load) */

/* bounded little-endian writer: NULL buf => size-only (still counts bytes). */
typedef struct { uint8_t *p; size_t cap, n; int ok; } wr_t;
static void wr_u32(wr_t *s, uint32_t v) {
    if (s->n + 4 > s->cap) { if (s->p) s->ok = 0; s->n += 4; return; }
    if (s->p) { s->p[s->n]=(uint8_t)v; s->p[s->n+1]=(uint8_t)(v>>8);
                s->p[s->n+2]=(uint8_t)(v>>16); s->p[s->n+3]=(uint8_t)(v>>24); }
    s->n += 4;
}
static void wr_i32(wr_t *s, int32_t v) { wr_u32(s, (uint32_t)v); }
static void wr_bytes(wr_t *s, const uint8_t *b, size_t len) {
    if (s->n + len > s->cap) { if (s->p) s->ok = 0; s->n += len; return; }
    if (s->p && len) memcpy(s->p + s->n, b, len);
    s->n += len;
}

static void pack_obj(wr_t *s, const arc_inv_world *w, const obj_t *o) {
    wr_u32(s, o->object_type);
    wr_u32(s, o->uid);                 /* ARC-01: identity survives the codec  */
    wr_u32(s, (uint32_t)o->is_prototype);
    int32_t proto = (o->proto && get(w, o->proto) && arc_inv_is_prototype(w, o->proto))
                        ? o->proto : 0;
    wr_i32(s, proto);
    /* gate round-6: persist the RESOLVED .pro id — an instance whose id
     * lives only on its prototype (chain resolution) must not lose its
     * identity across pack/unpack. */
    int32_t pro_id = o->pro_id;
    if (pro_id == ARC_INV_PRO_NONE) {
        /* gate round-18: generation-encoded self handle — a raw index handle
         * is rejected by get() on recycled slots and the resolved id would
         * silently collapse to PRO_NONE (lost .pro identity across pack). */
        int32_t h = (int32_t)((o->hgen << ARC_H_GEN_SHIFT) |
                              ((uint32_t)(o - w->pool) + 1u));
        pro_id = arc_inv_pro_id(w, h);
    }
    wr_i32(s, pro_id);                 /* ARC-01: .pro data foundation        */
    /* gate round-7: MATERIALIZE inheritable fields — write the chain-RESOLVED
     * value (plus its presence bit) for fields the object only inherits from
     * its prototype. A save is a self-contained snapshot: prototype bodies
     * do not travel in the blob, so without materialization a loaded
     * instance loses inherited weight/worth/charges/flags in a fresh world. */
    uint32_t present = o->present;
    uint32_t flags = o->flags;
    int32_t weight = o->weight, base_worth = o->base_worth;
    int32_t magic_worth = o->magic_worth, charges = o->charges;
    /* gate round-17: build self_h WITH the generation bits — a raw index
     * handle fails get()'s generation validation on recycled slots and the
     * chain getters below would silently fall back to defaults. */
    int32_t self_h = (int32_t)((o->hgen << ARC_H_GEN_SHIFT) |
                               ((uint32_t)(o - w->pool) + 1u));
    if (!(present & P_FLAGS))       { flags       = arc_inv_flags(w, self_h);       present |= P_FLAGS; }
    if (!(present & P_WEIGHT))      { weight      = arc_inv_weight(w, self_h);      present |= P_WEIGHT; }
    if (!(present & P_BASE_WORTH))  { base_worth  = arc_inv_base_worth(w, self_h);  present |= P_BASE_WORTH; }
    if (!(present & P_MAGIC_WORTH)) { magic_worth = arc_inv_magic_worth(w, self_h); present |= P_MAGIC_WORTH; }
    if (!(present & P_CHARGES))     { charges     = arc_inv_charges(w, self_h);     present |= P_CHARGES; }
    /* gate round-14: materialize inherited STRENGTH, too — a container's
     * carrying capacity derives from it, so a save/destroy/restore cycle
     * must not lose it (no public chain getter; walk the proto chain). */
    int32_t strength = o->strength;
    if (!(present & P_STRENGTH)) {
        const obj_t *pn = o->proto ? get(w, o->proto) : NULL;
        int depth = 0;
        while (pn && ++depth <= ARC_INV_MAX_PROTO_DEPTH) {
            if (pn->present & P_STRENGTH) { strength = pn->strength; present |= P_STRENGTH; break; }
            pn = pn->proto ? get(w, pn->proto) : NULL;
        }
    }
    wr_u32(s, flags);
    wr_u32(s, present);
    wr_i32(s, weight);
    wr_i32(s, base_worth);
    wr_i32(s, magic_worth);
    wr_i32(s, charges);
    wr_i32(s, o->quantity);
    wr_i32(s, o->location);
    wr_i32(s, o->gold);
    /* gate round-14: strength materialized above with the other fields    */
    wr_i32(s, strength);
    wr_u32(s, (uint32_t)o->raw_len);
    wr_bytes(s, o->raw, o->raw_len);   /* verbatim unknown bytes (§12)          */
}

int arc_inv_pack(const arc_inv_world *w, int32_t holder, uint8_t *buf,
                 size_t cap, size_t *out_len) {
    const obj_t *H = get(w, holder);
    if (!H || !out_len) return H ? ARC_INV_EINVAL : ARC_INV_ERANGE;
    wr_t s = { buf, buf ? cap : (size_t)-1, 0, 1 };
    wr_u32(&s, PACK_MAGIC);
    wr_u32(&s, PACK_VERSION);
    pack_obj(&s, w, H);
    wr_u32(&s, (uint32_t)H->item_count);
    for (size_t i = 0; i < H->item_count; i++) {
        const obj_t *I = get(w, H->items[i]);
        if (!I) return ARC_INV_ESTATE;
        pack_obj(&s, w, I);
    }
    /* v3 trailer: persist the world uid sequence. Deriving it from the packed
     * records alone (max uid + 1) re-issues ids of instances destroyed before
     * packing or living in another holder blob (ARC-01 review P2). */
    wr_u32(&s, w->next_uid);
    *out_len = s.n;
    if (buf && !s.ok) return ARC_INV_ERANGE;   /* cap too small                 */
    return ARC_INV_OK;
}

/* bounded little-endian reader. */
typedef struct { const uint8_t *p; size_t len, n; int ok; } rd_t;
static uint32_t rd_u32(rd_t *s) {
    if (s->n + 4 > s->len) { s->ok = 0; return 0; }
    uint32_t v = (uint32_t)s->p[s->n] | ((uint32_t)s->p[s->n+1] << 8) |
                 ((uint32_t)s->p[s->n+2] << 16) | ((uint32_t)s->p[s->n+3] << 24);
    s->n += 4;
    return v;
}
static int32_t rd_i32(rd_t *s) { return (int32_t)rd_u32(s); }

typedef struct {
    uint32_t type;
    uint32_t uid;               /* ARC-01: persistent instance identity       */
    int      is_proto;
    int32_t  proto;
    int32_t  pro_id;            /* ARC-01: .pro data foundation               */
    uint32_t flags;
    uint32_t present;
    int32_t  weight;
    int32_t  base_worth;
    int32_t  magic_worth;
    int32_t  charges;
    int32_t  quantity;
    int32_t  location;
    int32_t  gold;
    int32_t  strength;
    uint32_t raw_len;
    const uint8_t *raw;
} unk_rec_t;

static int unpack_record(rd_t *s, const arc_inv_world *w, unk_rec_t *rec,
                         uint32_t ver) {
    rec->type = rd_u32(s);
    /* gate-4 finding 2 (v1 COMPAT): v1 records carry no uid/pro_id fields —
     * leave them unset so restore assigns fresh allocator uids (pro_id then
     * resolves lazily through the prototype chain, as before ARC-01). */
    if (ver >= 2u) rec->uid = rd_u32(s); else rec->uid = 0;
    rec->is_proto = rd_u32(s) != 0;
    rec->proto = rd_i32(s);
    if (ver >= 2u) rec->pro_id = rd_i32(s); else rec->pro_id = ARC_INV_PRO_NONE;
    rec->flags = rd_u32(s);
    rec->present = rd_u32(s);
    rec->weight = rd_i32(s);
    rec->base_worth = rd_i32(s);
    rec->magic_worth = rd_i32(s);
    rec->charges = rd_i32(s);
    rec->quantity = rd_i32(s);
    rec->location = rd_i32(s);
    rec->gold = rd_i32(s);
    rec->strength = rd_i32(s);
    rec->raw_len = rd_u32(s);
    if (!s->ok) return 0;
    if (rec->raw_len > s->len - s->n) { s->ok = 0; return 0; }
    rec->raw = s->p + s->n;
    s->n += rec->raw_len;

    if (rec->gold < 0) return 0;
    if (rec->quantity < 1) return 0;
    /* ARC-01: uid must be a usable, world-unique identity (0/UINT32_MAX are
     * reserved; a duplicate would break never-reuse). v1 COMPAT: v1 records
     * store no uid at all — these checks are v2+ only. */
    if (ver >= 2u) {
        if (rec->uid == 0 || rec->uid == UINT32_MAX) return 0;
        if (arc_inv_find_uid(w, rec->uid) != 0) return 0;
    }
    if (!rules_stackable(w, rec->type)) {
        if (rec->quantity != 1) return 0;
    } else if (rec->quantity > rules_stack_cap(w)) {
        return 0;
    }
    if (rec->proto != 0 && (!get(w, rec->proto) || !arc_inv_is_prototype(w, rec->proto))) {
        return 0;
    }
    return 1;
}

static int instantiate_record(arc_inv_world *w, const unk_rec_t *rec, uint32_t ver,
                              int32_t *out_h) {
    /* gate-4 P1 fix: a restore is NOT a fresh allocation. Records with a
     * persisted uid stamp it directly (alloc_slot only) — going through
     * arc_inv_new made legitimately-written saves unloadable: restoring a
     * holder with uid UINT32_MAX-1 bumps next_uid to the reserved sentinel
     * and every subsequent CHILD record failed with EFULL. Only v1 records
     * (uid 0 = "not stored") draw a fresh uid from the live sequence. */
    int32_t h = 0;
    int rc = alloc_slot(w, &h);
    if (rc != ARC_INV_OK) return rc;
    obj_t *o = get(w, h);
    /* gate round-6: never TRUST the persisted proto HANDLE — it indexes the
     * OLD world; in this world the same index may hold a foreign prototype.
     * Relink happens BY IDENTITY after the pro_id stamp below; the handle
     * itself is dropped. */
    o->is_prototype = rec->is_proto ? 1 : 0;
    o->object_type = rec->type;
    /* ARC-01: restore the persistent identity; keep the uid sequence past the
     * highest restored id so no future object reuses one. gate-4 v1 COMPAT:
     * uid 0 means "not stored" — keep the allocator's fresh uid (and the
     * pro_id default) instead of stamping the reserved 0 onto the object. */
    if (rec->uid != 0) {
        o->uid = rec->uid;
        if (rec->uid >= w->next_uid) w->next_uid = rec->uid + 1;
    } else {
        uint32_t fresh = 0;
        rc = alloc_uid(w, &fresh);
        if (rc != ARC_INV_OK) {
            destroy_obj(w, h, 1);   /* restore context: recycle the slot  */
            return rc;
        }
        o->uid = fresh;
    }
    o->pro_id = rec->pro_id;
    /* gate round-6 identity relink: adopt a LIVE prototype of THIS world
     * carrying the SAME .pro id (the running session's prototype cache
     * qualifies); none in this world -> stay unlinked, the record's own
     * pro_id carries the identity. A foreign prototype can never be
     * adopted because the match is on the data id, not the handle.
     * gate round-8 v1 legacy: v1 records carry NO pro_id — the persisted
     * handle is the only link information, so v1.0.0 behavior is kept:
     * accept it when a live prototype occupies that handle in THIS world. */
    o->proto = 0;
    if (o->pro_id != ARC_INV_PRO_NONE) {
        for (size_t i = 0; i < w->count; i++) {
            obj_t *p = &w->pool[i];
            /* gate round-13: never link the object to ITSELF — a restored
             * prototype with its own id in the record would otherwise form
             * a self-referential proto chain (arc_inv_set_proto forbids
             * proto == h for exactly this reason). */
            if ((int32_t)i + 1 == (int32_t)((uint32_t)h & ARC_H_IDX_MASK)) continue;
            if (p->alive && p->is_prototype && p->pro_id == o->pro_id) {
                o->proto = (int32_t)((p->hgen << ARC_H_GEN_SHIFT) | (uint32_t)(i + 1));
                break;
            }
        }
    } else if (ver == 1u && rec->proto != 0) {
        /* gate round-10 P2: the handle fallback is v1-ONLY — a v2/v3 record
         * without a data id must NOT adopt whatever prototype happens to
         * occupy that handle in this world (foreign inheritance). */
        obj_t *p = get(w, rec->proto);
        if (p && p->alive && p->is_prototype) o->proto = rec->proto;
    }
    o->flags = rec->flags;
    o->present = rec->present;
    o->weight = rec->weight;
    o->base_worth = rec->base_worth;
    o->magic_worth = rec->magic_worth;
    o->charges = rec->charges;
    o->quantity = rec->quantity;
    o->location = rec->location;
    o->gold = rec->gold;
    o->strength = rec->strength;
    if (rec->raw_len) {
        rc = arc_inv_set_raw(w, h, rec->raw, rec->raw_len);
        if (rc != ARC_INV_OK) {
            destroy_obj(w, h, 1);   /* restore context: recycle the slot  */
            return rc;
        }
    }
    *out_h = h;
    return ARC_INV_OK;
}

int arc_inv_unpack(arc_inv_world *w, const uint8_t *buf, size_t len,
                   int32_t *out_holder) {
    if (!w || !buf || !out_holder) return ARC_INV_EINVAL;
    /* gate-4 finding 3 (rollback completeness): a FAILED load must leave the
     * world exactly as it was — including the uid sequence. Uids burned by a
     * restore that never committed never reached a live world (every object
     * is destroyed below), so resetting cannot reuse a live id; without the
     * reset one corrupt save permanently scars the allocator (worst case:
     * permanently EFULL after a truncated exhausted save). */
    uint32_t saved_next_uid = w->next_uid;
    int32_t holder = 0;
    int32_t *children = NULL;
    size_t created_count = 0;
    int rc = ARC_INV_ERANGE;
    rd_t s = { buf, len, 0, 1 };
    if (rd_u32(&s) != PACK_MAGIC) return ARC_INV_EINVAL;
    uint32_t ver = rd_u32(&s);
    /* gate-4 finding 2 (v1 COMPAT): released arcport v1.0.0 wrote version-1
     * payloads (records without uid/pro_id) — they stay loadable and are
     * migrated on restore (fresh uids, lazy pro_id). The WRITER stays v3. */
    if (ver != 1u && ver != 2u && ver != 3u) return ARC_INV_EINVAL;

    unk_rec_t hrec;
    if (!unpack_record(&s, w, &hrec, ver)) goto fail;
    uint32_t n = rd_u32(&s);
    if (!s.ok) goto fail;
    if (n > (s.len - s.n) / 48) goto fail;

    rc = instantiate_record(w, &hrec, ver, &holder);
    if (rc != ARC_INV_OK) goto fail;

    if (n > 0) {
        children = malloc(n * sizeof(int32_t));
        if (!children) {
            rc = ARC_INV_ENOMEM;
            goto fail;
        }
    }

    for (uint32_t i = 0; i < n; i++) {
        unk_rec_t crec;
        if (!unpack_record(&s, w, &crec, ver)) {
            rc = ARC_INV_ERANGE;
            goto fail;
        }
        int32_t it = 0;
        rc = instantiate_record(w, &crec, ver, &it);
        if (rc != ARC_INV_OK) goto fail;
        children[created_count++] = it;

        rc = arc_inv_insert(w, holder, it, crec.location);
        if (rc != ARC_INV_OK) goto fail;
    }

    if (ver >= 3u) {
        /* v3 trailer: restore the persisted uid sequence. gate-4 finding 3:
         * a truncated trailer must roll the whole restore BACK (same
         * machinery as record failures) — objects are only committed once
         * the entire blob is valid, so free(children) happens after this.
         * gate-4 finding 4: seq == UINT32_MAX encodes the legitimately
         * EXHAUSTED allocator state — restore it instead of ignoring it (a
         * fresh-looking sequence would reuse uids after load). seq == 0 is
         * the only "not stored" value. */
        uint32_t seq = rd_u32(&s);
        if (!s.ok) { rc = ARC_INV_ERANGE; goto fail; }
        if (seq == UINT32_MAX || (seq != 0 && seq > w->next_uid)) w->next_uid = seq;
    }
    free(children);
    *out_holder = holder;
    return ARC_INV_OK;

fail:
    /* full rollback: destroy every object the failed restore created and
     * reset the uid sequence to its entry value (see saved_next_uid above).
     * destroy_obj(.., 1): rollback-created objects were never live, so even
     * PROTOTYPE slots recycle safely here (no handle can alias). */
    w->next_uid = saved_next_uid;
    for (size_t k = created_count; k > 0; k--) {
        arc_inv_remove(w, children[k - 1]);
        destroy_obj(w, children[k - 1], 1);
    }
    free(children);
    if (holder) destroy_obj(w, holder, 1);
    return rc;
}
