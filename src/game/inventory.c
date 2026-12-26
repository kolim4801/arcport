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
    int32_t  dur_cur, dur_max;
    uint8_t  has_dur;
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
        case ARC_INV_ECORRUPT:  return "corrupt data";
        default:                return "unknown error";
    }
}

/* ---- AutoEquip MES rules (§7.2) ------------------------------------------ */
static const char *mes_skip_space(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\v' || *p == '\f'))
        p++;
    return p;
}

static int mes_read_int(const char **cursor, const char *end, int32_t *out) {
    const char *p = mes_skip_space(*cursor, end);
    if (p == end) return 0;
    int negative = *p == '-';
    if (negative || *p == '+') p++;
    const char *digits = p;
    int64_t value = 0;
    int64_t limit = (int64_t)INT32_MAX + negative;
    while (p < end && *p >= '0' && *p <= '9') {
        value = value * 10 + (*p++ - '0');
        if (value > limit) return 0;
    }
    if (p == digits) return 0;
    const char *next = mes_skip_space(p, end);
    if (p < end && next == p) return 0;
    *out = (int32_t)(negative ? -value : value);
    *cursor = next;
    return 1;
}

/* Find a field's closing brace, stopping at a new opener for row recovery. */
static const char *mes_field_end(const char *p, const char *end) {
    while (p < end && *p != '}' && *p != '{') p++;
    return p;
}

static int autoequip_append(arc_inv_autoequip_table *tbl,
                            arc_inv_autoequip_entry entry) {
    if (tbl->count == tbl->cap) {
        size_t max_cap = SIZE_MAX / sizeof *tbl->entries;
        if (tbl->cap == max_cap) return ARC_INV_ENOMEM;
        size_t cap = tbl->cap > max_cap / 2 ? max_cap : tbl->cap * 2;
        if (cap == 0) cap = 1;
        arc_inv_autoequip_entry *entries = realloc(tbl->entries,
                                                   cap * sizeof *entries);
        if (!entries) return ARC_INV_ENOMEM;
        tbl->entries = entries;
        tbl->cap = cap;
    }
    tbl->entries[tbl->count++] = entry;
    return ARC_INV_OK;
}

static int autoequip_parse_line(const char *p, const char *end,
                                arc_inv_autoequip_table *out) {
    size_t start_count = out->count;
    for (;;) {
        p = mes_skip_space(p, end);
        if (p == end) return ARC_INV_OK;
        if (end - p >= 2 && p[0] == '/' && p[1] == '/')
            return ARC_INV_OK;
        if (*p != '{') goto malformed;

        const char *key = p + 1;
        arc_inv_autoequip_entry entry = { .priority = 1 };
        p = mes_field_end(key, end);
        if (p == end || *p != '}') goto malformed;
        const char *key_end = p;
        if (!mes_read_int(&key, key_end, &entry.key) || key != key_end)
            goto malformed;
        p = mes_skip_space(p + 1, end);
        if (p == end || *p != '{') goto malformed;
        const char *body = p + 1;
        p = mes_field_end(body, end);
        if (p == end || *p != '}') goto malformed;
        const char *body_end = p;
        if (!mes_read_int(&body, body_end, &entry.proto_id)) goto malformed;
        if (body < body_end && !mes_read_int(&body, body_end, &entry.priority))
            goto malformed;
        if (body != body_end) goto malformed;
        if (entry.priority <= 0) entry.priority = 1;
        int rc = autoequip_append(out, entry);
        if (rc != ARC_INV_OK) return rc;
        p++;
    }

malformed:
    out->count = start_count;
    return ARC_INV_OK;
}

static int autoequip_entry_cmp(const void *va, const void *vb) {
    const arc_inv_autoequip_entry *a = va, *b = vb;
    if (a->proto_id != b->proto_id) return a->proto_id < b->proto_id ? -1 : 1;
    if (a->priority != b->priority) return a->priority > b->priority ? -1 : 1;
    return 0;
}

int arc_inv_autoequip_parse_mes(const char *text, size_t len,
                               arc_inv_autoequip_table *out) {
    if (!out) return ARC_INV_EINVAL;
    *out = (arc_inv_autoequip_table){0};
    if (!text || len > PTRDIFF_MAX) return ARC_INV_EINVAL;
    const char *end = text + len;
    while (text < end) {
        const char *line_end = text;
        const char *comment = NULL;
        while (line_end < end && *line_end != '\n' && *line_end != '\r') {
            if (!comment && end - line_end >= 2 &&
                line_end[0] == '/' && line_end[1] == '/')
                comment = line_end;
            line_end++;
        }
        int rc = autoequip_parse_line(text, comment ? comment : line_end, out);
        if (rc != ARC_INV_OK) {
            arc_inv_autoequip_free(out);
            return rc;
        }
        text = line_end < end ? line_end + 1 : end;
    }
    if (out->count > 1)
        qsort(out->entries, out->count, sizeof *out->entries, autoequip_entry_cmp);
    return ARC_INV_OK;
}

void arc_inv_autoequip_free(arc_inv_autoequip_table *tbl) {
    if (!tbl) return;
    free(tbl->entries);
    *tbl = (arc_inv_autoequip_table){0};
}

int32_t arc_inv_autoequip_rank(const arc_inv_autoequip_table *tbl,
                              int32_t pro_id) {
    if (!tbl || !tbl->entries) return 0;
    size_t lo = 0, hi = tbl->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (tbl->entries[mid].proto_id < pro_id) lo = mid + 1;
        else hi = mid;
    }
    return lo < tbl->count && tbl->entries[lo].proto_id == pro_id
        ? tbl->entries[lo].priority : 0;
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

static int rules_slot_accepts_item(const arc_inv_world *w, int32_t slot,
                                   int32_t item) {
    const obj_t *I = get(w, item);
    if (!I) return 0;
    if (w->rules.slot_accepts_item)
        return w->rules.slot_accepts_item(w->rules.user, w, slot, item) != 0;
    return rules_slot_accepts(w, slot, I->object_type);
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
        if (!rules_slot_accepts_item(w, slot, item)) return ARC_INV_ETYPE;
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
        if (!rules_slot_accepts_item(w, slot, item)) return ARC_INV_ETYPE;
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
int arc_inv_set_durability(arc_inv_world *w, int32_t h, int32_t cur, int32_t max) {
    obj_t *o = get(w, h);
    if (!o) return ARC_INV_ERANGE;
    if (max <= 0 && !o->has_dur) return ARC_INV_OK;
    if (o->is_prototype || max <= 0) return ARC_INV_EINVAL;
    if (cur < 0) cur = 0;
    if (cur > max) cur = max;
    if (o->has_dur && o->dur_cur == cur && o->dur_max == max) return ARC_INV_OK;
    o->dur_cur = cur; o->dur_max = max; o->has_dur = 1;
    w->gen++;
    return ARC_INV_OK;
}
int arc_inv_durability(const arc_inv_world *w, int32_t h, int32_t *out_cur, int32_t *out_max) {
    const obj_t *o = get(w, h);
    if (!o || !o->has_dur) return 0;
    if (out_cur) *out_cur = o->dur_cur;
    if (out_max) *out_max = o->dur_max;
    return 1;
}
/* True if two objects are "identical" for stacking: same type/proto/fields/flags/raw. */
static int identical(const obj_t *a, const obj_t *b) {
    if (a->object_type != b->object_type || a->proto != b->proto ||
        a->flags != b->flags || a->present != b->present ||
        a->weight != b->weight || a->base_worth != b->base_worth ||
        a->magic_worth != b->magic_worth || a->charges != b->charges)
        return 0;
    if (a->has_dur != b->has_dur || (a->has_dur &&
        (a->dur_cur != b->dur_cur || a->dur_max != b->dur_max))) return 0;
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
    n->dur_cur = o->dur_cur; n->dur_max = o->dur_max; n->has_dur = o->has_dur;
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
    int64_t hi = 0;
    uint64_t lo = 0;
    for (size_t i = 0; i < H->item_count; i++) {
        int32_t it = H->items[i];
        int64_t wq = (int64_t)arc_inv_weight(w, it) * (int64_t)arc_inv_quantity(w, it);
        uint64_t ulo = (uint64_t)wq;
        int64_t uhi = wq < 0 ? -1 : 0;
        uint64_t nlo = lo + ulo;
        int64_t carry = nlo < lo ? 1 : 0;
        lo = nlo;
        hi += uhi + carry;
    }
    if (hi > 0 || (hi == 0 && lo > (uint64_t)INT64_MAX)) return INT64_MAX;
    if (hi < -1 || (hi == -1 && lo < (uint64_t)INT64_MIN)) return INT64_MIN;
    return (int64_t)lo;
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
    int64_t weight = carried64(w, holder);
    if (weight > INT32_MAX) return INT32_MAX;
    if (weight < INT32_MIN) return INT32_MIN;
    return (int32_t)weight;
}
int32_t arc_inv_carry_capacity(const arc_inv_world *w, int32_t holder) {
    if (!get(w, holder)) return 0;
    const obj_t *s = resolve(w, holder, P_STRENGTH);
    return rules_capacity(w, s ? s->strength : 0);
}
int arc_inv_encumbrance_tier(arc_inv_world *w, int32_t holder) {
    int64_t weight = carried64(w, holder);
    int64_t capacity = arc_inv_carry_capacity(w, holder);
    /* Check against the int32 capacity before multiplying the weight. */
    if (weight > capacity) return ARC_INV_ENC_HEAVY;
    if (weight <= 0) return ARC_INV_ENC_NONE;
    if (capacity <= 0) return ARC_INV_ENC_HEAVY;
    if (weight * 2 <= capacity) return ARC_INV_ENC_NONE;
    if (weight * 4 <= capacity * 3) return ARC_INV_ENC_LIGHT;
    return ARC_INV_ENC_MEDIUM;
}
int arc_inv_encumbered(arc_inv_world *w, int32_t holder) {
    return arc_inv_encumbrance_tier(w, holder) == ARC_INV_ENC_HEAVY;
}

/* ---- equip / wield (§7) --------------------------------------------------- */
int arc_inv_wield(arc_inv_world *w, int32_t holder, int32_t item, int32_t slot) {
    obj_t *H = get(w, holder), *I = get(w, item);
    if (!H || !I) return ARC_INV_ERANGE;
    if (slot < 0 || slot >= rules_equip_slots(w)) return ARC_INV_ERANGE;
    if (I->parent != holder) return ARC_INV_ENOTFOUND;   /* must already hold it */
    if (!rules_slot_accepts_item(w, slot, item)) return ARC_INV_ETYPE;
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

static int auto_equip_score_item(const arc_inv_world *w, int32_t holder,
                                 int32_t slot, int32_t item,
                                 int32_t rank, int32_t *out_rank,
                                 int64_t *out_score) {
    const obj_t *I = get(w, item);
    if (!I || I->is_prototype || (arc_inv_flags(w, item) & ARC_IF_BROKEN) ||
        !rules_slot_accepts_item(w, slot, item)) return 0;
    if (I->has_dur && I->dur_max > 0 && I->dur_cur <= 0) return 0;
    int64_t score;
    if (w->rules.auto_equip_score) {
        score = w->rules.auto_equip_score(w->rules.user, w, holder, slot, item);
    } else {
        uint32_t flags = arc_inv_flags(w, item);
        int32_t worth = arc_inv_base_worth(w, item);
        if ((flags & ARC_IF_IDENTIFIED) && (flags & ARC_IF_MAGICAL)) {
            int32_t magic = arc_inv_magic_worth(w, item);
            if (magic > worth) worth = magic;
        }
        score = (int64_t)(worth > 0 ? worth : 0) + 1;
    }
    if (score <= 0) return 0;
    *out_rank = rank; *out_score = score;
    return 1;
}

static int32_t plan_slot_of(const int32_t *plan, int32_t slots, int32_t item) {
    for (int32_t s = 0; s < slots; ++s)
        if (plan[s] == item) return s;
    return -1;
}

typedef struct { int64_t hi; uint64_t lo; } i128_t;
typedef struct { int64_t filled, rank; i128_t score, erank, escore; int64_t kept_eq, kept_same, order; } eq_wt;

static i128_t i128_add(i128_t a, i128_t b) {
    i128_t r;
    r.lo = a.lo + b.lo;
    r.hi = a.hi + b.hi + (r.lo < a.lo);
    return r;
}
static i128_t i128_neg(i128_t a) {
    i128_t r;
    r.lo = UINT64_C(0) - a.lo;
    r.hi = (int64_t)(UINT64_C(0) - (uint64_t)a.hi - (r.lo != 0));
    return r;
}
static int i128_cmp(i128_t a, i128_t b) {
    if (a.hi != b.hi) return a.hi < b.hi ? -1 : 1;
    if (a.lo != b.lo) return a.lo < b.lo ? -1 : 1;
    return 0;
}
static i128_t i128_mul_neg(int64_t val, uint64_t weight) {
    uint64_t mag = val < 0 ? UINT64_C(0) - (uint64_t)val : (uint64_t)val;
    uint64_t a0 = (uint32_t)mag, a1 = mag >> 32;
    uint64_t b0 = (uint32_t)weight, b1 = weight >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t lo = p00, add = p01 << 32;
    uint64_t carry = lo + add < lo;
    lo += add;
    add = p10 << 32;
    carry += lo + add < lo;
    lo += add;
    uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + carry;
    i128_t r = { (int64_t)hi, lo };
    return val < 0 ? r : i128_neg(r);
}

static eq_wt eq_add(eq_wt a, eq_wt b) {
    eq_wt r;
    r.filled = a.filled + b.filled; r.rank = a.rank + b.rank;
    r.score = i128_add(a.score, b.score);
    r.erank = i128_add(a.erank, b.erank);
    r.escore = i128_add(a.escore, b.escore);
    r.kept_eq = a.kept_eq + b.kept_eq;
    r.kept_same = a.kept_same + b.kept_same;
    r.order = a.order + b.order;
    return r;
}
static eq_wt eq_sub(eq_wt a, eq_wt b) {
    eq_wt neg = { -b.filled, -b.rank, i128_neg(b.score), i128_neg(b.erank),
                  i128_neg(b.escore), -b.kept_eq, -b.kept_same, -b.order };
    return eq_add(a, neg);
}
static int eq_cmp(eq_wt a, eq_wt b) {
    if (a.filled != b.filled) return a.filled < b.filled ? -1 : 1;
    if (a.rank != b.rank) return a.rank < b.rank ? -1 : 1;
    int c = i128_cmp(a.score, b.score); if (c) return c;
    c = i128_cmp(a.erank, b.erank); if (c) return c;
    c = i128_cmp(a.escore, b.escore); if (c) return c;
    if (a.kept_eq != b.kept_eq) return a.kept_eq < b.kept_eq ? -1 : 1;
    if (a.kept_same != b.kept_same) return a.kept_same < b.kept_same ? -1 : 1;
    if (a.order != b.order) return a.order < b.order ? -1 : 1;
    return 0;
}

static int find_free_pack_cell(const arc_inv_world *w, const obj_t *H,
                               int32_t *cursor) {
    int32_t cell = *cursor;
    for (;;) {
        int used = 0;
        for (size_t i = 0; i < H->item_count; ++i) {
            const obj_t *I = get(w, H->items[i]);
            if (I && I->location == cell) { used = 1; break; }
        }
        if (!used) { *cursor = cell + 1; return cell; }
        ++cell;
    }
}

static int auto_equip(arc_inv_world *w, int32_t holder, int empty_only) {
    int32_t slots = rules_equip_slots(w);
    if (slots > ARC_INV_MAX_EQUIP_SLOTS) return ARC_INV_ERANGE;
    obj_t *H = get(w, holder);
    if (!H) return ARC_INV_ERANGE;
    if (H->is_prototype) return ARC_INV_ETYPE;
    if (H->item_count == 0 || slots <= 0) return ARC_INV_OK;
    size_t m = 0, k = 0;
    for (int32_t s = 0; s < slots; ++s)
        if (!(empty_only && arc_inv_wielded_in(w, holder, s))) ++m;
    if (m == 0) return ARC_INV_OK;
    if (H->item_count > SIZE_MAX / sizeof(int32_t)) return ARC_INV_ENOMEM;
    int32_t *orig_loc = calloc(H->item_count ? H->item_count : 1, sizeof *orig_loc);
    int32_t *plan = calloc((size_t)slots, sizeof *plan);
    int32_t *orig_plan = calloc((size_t)slots, sizeof *orig_plan);
    int32_t *rows = NULL;
    int32_t *items = NULL;
    int32_t *item_rank = NULL;
    int64_t *slot_score = NULL;
    size_t *item_idx = NULL, *p = NULL, *way = NULL;
    eq_wt *u = NULL, *v = NULL, *mins = NULL;
    uint8_t *used = NULL, *has_min = NULL;
    if (!orig_loc || !plan || !orig_plan) {
        free(orig_loc); free(plan); free(orig_plan);
        return ARC_INV_ENOMEM;
    }
    for (size_t i = 0; i < H->item_count; ++i)
        orig_loc[i] = get(w, H->items[i])->location;
    for (int32_t slot = 0; slot < slots; ++slot)
        plan[slot] = orig_plan[slot] = arc_inv_wielded_in(w, holder, slot);
    rows = calloc(m, sizeof *rows);
    items = calloc(H->item_count, sizeof *items);
    item_idx = calloc(H->item_count, sizeof *item_idx);
    if (!rows || !items || !item_idx) goto alloc_fail;
    size_t row = 0;
    for (int32_t s = 0; s < slots; ++s)
        if (!(empty_only && plan[s])) rows[row++] = s;
    for (size_t i = 0; i < H->item_count; ++i) {
        if (empty_only && arc_inv_loc_is_equip(orig_loc[i])) continue;
        items[k] = H->items[i];
        item_idx[k++] = i;
    }
    size_t kept_rows = 0;
    for (size_t r = 0; r < m; ++r) {
        int eligible = 0;
        for (size_t j = 0; j < k; ++j) {
            int32_t rank;
            int64_t score;
            if (auto_equip_score_item(w, holder, rows[r], items[j], 0,
                                      &rank, &score)) {
                eligible = 1;
                break;
            }
        }
        if (eligible) rows[kept_rows++] = rows[r];
        else plan[rows[r]] = 0;
    }
    m = kept_rows;
    if (k == 0) {
        goto apply_plan;
    }
    if (m == 0) goto apply_plan;
    if (k > SIZE_MAX - m) goto alloc_fail;
    if (k > SIZE_MAX / sizeof *item_rank) goto alloc_fail;
    item_rank = calloc(k, sizeof *item_rank);
    if (!item_rank) goto alloc_fail;
    if (w->rules.autoequip_rules) {
        for (size_t j = 0; j < k; ++j) {
            int32_t pro_id = arc_inv_pro_id(w, items[j]);
            if (pro_id != ARC_INV_PRO_NONE)
                item_rank[j] = arc_inv_autoequip_rank(w->rules.autoequip_rules, pro_id);
        }
    }
    if (m <= 64 && k <= 256) {
        if (m != 0 && k > SIZE_MAX / m) goto alloc_fail;
        size_t score_count = m * k;
        if (score_count > SIZE_MAX / sizeof *slot_score) goto alloc_fail;
        slot_score = calloc(score_count, sizeof *slot_score);
        if (!slot_score) goto alloc_fail;
        for (size_t r = 0; r < m; ++r) {
            for (size_t j = 0; j < k; ++j) {
                int32_t rank;
                int64_t score;
                if (auto_equip_score_item(w, holder, rows[r], items[j],
                                          item_rank[j], &rank, &score))
                    slot_score[r * k + j] = score;
            }
        }
    }
    size_t cols = k + m;
    if (m == SIZE_MAX || cols == SIZE_MAX ||
        m + 1 > SIZE_MAX / sizeof *u || cols + 1 > SIZE_MAX / sizeof *v ||
        cols + 1 > SIZE_MAX / sizeof *p || cols + 1 > SIZE_MAX / sizeof *way ||
        cols + 1 > SIZE_MAX / sizeof *mins) goto alloc_fail;
    u = calloc(m + 1, sizeof *u); v = calloc(cols + 1, sizeof *v);
    p = calloc(cols + 1, sizeof *p); way = calloc(cols + 1, sizeof *way);
    used = calloc(cols + 1, sizeof *used); has_min = calloc(cols + 1, sizeof *has_min);
    mins = calloc(cols + 1, sizeof *mins);
    if (!u || !v || !p || !way || !used || !has_min || !mins) goto alloc_fail;
    /* Hungarian shortest augmenting paths over lexicographic costs. */
    for (size_t i = 1; i <= m; ++i) {
        p[0] = i; size_t j0 = 0;
        memset(used, 0, (cols + 1) * sizeof *used);
        memset(has_min, 0, (cols + 1) * sizeof *has_min);
        do {
            used[j0] = 1; size_t i0 = p[j0], j1 = 0;
            for (size_t j = 1; j <= cols; ++j) if (!used[j]) {
                eq_wt edge = {0};
                int eligible = 1;
                if (j - 1 < k) {
                    int32_t rank; int64_t score;
                    int32_t item = items[j - 1];
                    int valid;
                    if (slot_score) {
                        score = slot_score[(i0 - 1) * k + (j - 1)];
                        rank = item_rank[j - 1];
                        valid = score > 0;
                    } else {
                        valid = auto_equip_score_item(w, holder, rows[i0 - 1],
                                                      item, item_rank[j - 1],
                                                      &rank, &score);
                    }
                    if (valid) {
                        int32_t loc = orig_loc[item_idx[j - 1]];
                        int32_t orig_slot = arc_inv_loc_is_equip(loc)
                                                ? arc_inv_loc_slot(loc) : -1;
                        edge.filled = -1; edge.rank = -(int64_t)rank;
                        edge.score = i128_mul_neg(score, 1);
                        uint64_t slot_weight = (uint64_t)(m - (i0 - 1));
                        edge.erank = i128_mul_neg(rank, slot_weight);
                        edge.escore = i128_mul_neg(score, slot_weight);
                        edge.kept_eq = orig_slot >= 0 ? -1 : 0;
                        edge.kept_same = item == orig_plan[rows[i0 - 1]] ? -1 : 0;
                        edge.order = (int64_t)item_idx[j - 1];
                    } else {
                        eligible = 0;
                    }
                }
                if (eligible) {
                    eq_wt cur = eq_sub(eq_sub(edge, u[i0]), v[j]);
                    if (!has_min[j] || eq_cmp(cur, mins[j]) < 0) {
                        mins[j] = cur; has_min[j] = 1; way[j] = j0;
                    }
                }
                if (has_min[j] && (!j1 || eq_cmp(mins[j], mins[j1]) < 0)) j1 = j;
            }
            eq_wt delta = mins[j1];
            for (size_t j = 0; j <= cols; ++j) {
                if (used[j]) { u[p[j]] = eq_add(u[p[j]], delta); v[j] = eq_sub(v[j], delta); }
                else if (has_min[j]) mins[j] = eq_sub(mins[j], delta);
            }
            j0 = j1;
        } while (p[j0] != 0);
        do { size_t j1 = way[j0]; p[j0] = p[j1]; j0 = j1; } while (j0);
    }
    for (size_t r = 0; r < m; ++r) plan[rows[r]] = 0;
    for (size_t j = 1; j <= k; ++j) if (p[j]) plan[rows[p[j] - 1]] = items[j - 1];
apply_plan:
    ;
    int32_t next_cell = 0;
    int32_t displaced[ARC_INV_MAX_EQUIP_SLOTS] = {0};
    int32_t swap_loc[ARC_INV_MAX_EQUIP_SLOTS];
    for (int32_t slot = 0; slot < slots; ++slot) {
        int32_t cur = orig_plan[slot];
        swap_loc[slot] = -1;
        int32_t incoming = plan[slot];
        if (incoming) {
            for (size_t i = 0; i < H->item_count; ++i)
                if (H->items[i] == incoming) { swap_loc[slot] = orig_loc[i]; break; }
        }
        if (cur && plan_slot_of(plan, slots, cur) < 0) displaced[slot] = cur;
    }
    for (int32_t slot = 0; slot < slots; ++slot) {
        if (plan[slot]) get(w, plan[slot])->location = ARC_INV_EQUIP(slot);
    }
    for (int32_t slot = 0; slot < slots; ++slot) {
        if (!displaced[slot] || swap_loc[slot] < 0) continue;
        int occupied = 0;
        for (size_t i = 0; i < H->item_count; ++i) {
            const obj_t *I = get(w, H->items[i]);
            if (I && I->location == swap_loc[slot]) { occupied = 1; break; }
        }
        if (!occupied) {
            get(w, displaced[slot])->location = swap_loc[slot];
            displaced[slot] = 0;
        }
    }
    for (int32_t slot = 0; slot < slots; ++slot) {
        if (displaced[slot])
            get(w, displaced[slot])->location = find_free_pack_cell(w, H, &next_cell);
    }
    if (!empty_only) {
        for (size_t i = 0; i < H->item_count; ++i) {
            obj_t *I = get(w, H->items[i]);
            if (I && arc_inv_loc_is_equip(I->location) &&
                arc_inv_loc_slot(I->location) >= slots)
                I->location = find_free_pack_cell(w, H, &next_cell);
        }
    }
    int changed = 0;
    for (size_t i = 0; i < H->item_count; ++i)
        if (get(w, H->items[i])->location != orig_loc[i]) { changed = 1; break; }
    if (changed) w->gen++;
    free(orig_loc); free(plan); free(orig_plan); free(rows); free(items); free(item_idx);
    free(item_rank); free(slot_score); free(u); free(v);
    free(p); free(way); free(used); free(has_min); free(mins);
    return ARC_INV_OK;

alloc_fail:
    free(orig_loc); free(plan); free(orig_plan); free(rows); free(items); free(item_idx);
    free(item_rank); free(slot_score); free(u); free(v);
    free(p); free(way); free(used); free(has_min); free(mins);
    return ARC_INV_ENOMEM;
}

int arc_inv_auto_equip(arc_inv_world *w, int32_t holder) {
    return auto_equip(w, holder, 0);
}

int arc_inv_auto_equip_empty(arc_inv_world *w, int32_t holder) {
    return auto_equip(w, holder, 1);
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
        if (!rules_slot_accepts_item(w, slot, item)) return ARC_INV_ETYPE;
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
#define PACK_VERSION 4u  /* v2: + uid + pro_id; v3: + uid-sequence trailer; v4: + durability */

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
    wr_u32(s, (uint32_t)o->has_dur);
    wr_i32(s, o->dur_cur);
    wr_i32(s, o->dur_max);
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
    uint32_t has_dur;
    int32_t dur_cur;
    int32_t dur_max;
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
    rec->has_dur = 0;
    rec->dur_cur = 0;
    rec->dur_max = 0;
    if (ver >= 4u) {
        rec->has_dur = rd_u32(s);
        rec->dur_cur = rd_i32(s);
        rec->dur_max = rd_i32(s);
        if (!s->ok) return 0;
        if (rec->has_dur != 0u && rec->has_dur != 1u) return -1;
        if (rec->has_dur == 1u &&
            (rec->dur_max <= 0 || rec->dur_cur < 0 || rec->dur_cur > rec->dur_max))
            return -1;
    }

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
    o->has_dur = (int)rec->has_dur;
    o->dur_cur = rec->dur_cur;
    o->dur_max = rec->dur_max;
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
    /* v1/v2/v3 payloads remain loadable; v4 adds per-record durability. */
    if (ver < 1u || ver > 4u) return ARC_INV_EINVAL;

    unk_rec_t hrec;
    int record_rc = unpack_record(&s, w, &hrec, ver);
    if (record_rc <= 0) {
        if (record_rc < 0) rc = ARC_INV_ECORRUPT;
        goto fail;
    }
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
        record_rc = unpack_record(&s, w, &crec, ver);
        if (record_rc <= 0) {
            rc = record_rc < 0 ? ARC_INV_ECORRUPT : ARC_INV_ERANGE;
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
