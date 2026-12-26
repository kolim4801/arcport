/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-09 Magick and Tech core rules implementation (B-125 / D-130).
 *
 * Integer-only, float-free (D-025/D-026), libc-only rules module:
 * - MES Rules-table re-parsers for magictech.mes and schematic.mes.
 * - Raw token retention & fail-safe arity handling (T-MT-1..3).
 * - Fatigue cost, free casts, floor policy (block vs collapse) (T-MT-4).
 * - Maintained spell set & fixed-tick fatigue drain with auto-drop (T-MT-5).
 * - Timed effects with SA-12 TimeEvent scheduling & exact-once expiry (T-MT-6).
 * - Aptitude integer maths, deltas, sector bias & cross-penalty (T-MT-7).
 * - Object round-trip & opaque-container fallback on unknown wire types (T-MT-8).
 * - Tech crafting & SA-19 co-op MagicTech routing (T-MT-9).
 */
#include "game/magictech.h"

#include <stdio.h>
#include <string.h>
#include <limits.h>

const char *arc_mt_strerror(int code) {
    switch (code) {
    case ARC_MT_OK:         return "OK";
    case ARC_MT_EINVAL:     return "invalid argument";
    case ARC_MT_ERANGE:     return "out of range";
    case ARC_MT_EFULL:      return "table or set full";
    case ARC_MT_EARITY:     return "arity mismatch / unmapped columns";
    case ARC_MT_ENOFATIGUE: return "insufficient fatigue";
    case ARC_MT_EDENIED:    return "action denied / resisted";
    case ARC_MT_ENOENT:     return "entry not found";
    case ARC_MT_ESTOP:      return "unknown wire type / boundary stop";
    default:                return "unknown error";
    }
}

/* Helper to parse signed 32-bit integer token */
static int parse_int32(const char *tok, size_t len, int32_t *out) {
    if (len == 0) return 0;
    int neg = 0;
    size_t i = 0;
    if (tok[0] == '-') {
        neg = 1;
        i++;
    } else if (tok[0] == '+') {
        i++;
    }
    if (i >= len) return 0;

    int64_t val = 0;
    for (; i < len; i++) {
        if (tok[i] < '0' || tok[i] > '9') return 0;
        val = val * 10 + (tok[i] - '0');
        if (val > (int64_t)INT32_MAX + 1LL) return 0;
    }
    if (neg) val = -val;
    if (val < (int64_t)INT32_MIN || val > (int64_t)INT32_MAX) return 0;
    *out = (int32_t)val;
    return 1;
}

int arc_mt_parse_spell_entry(const arc_mes_entry *entry, arc_mt_spell *out) {
    if (!entry || !out) return ARC_MT_EINVAL;
    memset(out, 0, sizeof(*out));
    out->spell_index = entry->index;
    out->raw_text = entry->text;
    out->raw_len = entry->text_len;

    const char *p = entry->text;
    const char *end = p + entry->text_len;
    int32_t parsed_ints[ARC_MT_SPELL_COLS];
    const char *tok_starts[ARC_MT_SPELL_COLS + 1];
    int count = 0;
    int err = 0;

    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
            p++;
        }
        if (p >= end) break;
        const char *tok_start = p;
        while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            p++;
        }
        size_t tok_len = (size_t)(p - tok_start);

        if (count < ARC_MT_SPELL_COLS) {
            tok_starts[count] = tok_start;
            if (!parse_int32(tok_start, tok_len, &parsed_ints[count])) {
                err = 1;
            }
            count++;
        } else if (count == ARC_MT_SPELL_COLS) {
            tok_starts[count] = tok_start;
            count++;
        } else {
            count++;
        }
    }

    if (err || count < ARC_MT_SPELL_COLS) {
        out->status = ARC_MT_EARITY;
        out->decoded = 0;
        out->unmapped = 1;
        out->has_unmapped_extra = 0;
        return ARC_MT_EARITY;
    }

    out->fatigue_cost  = parsed_ints[0];
    out->maintain_cost = parsed_ints[1];
    out->target_kind   = parsed_ints[2];
    out->range         = parsed_ints[3];
    out->duration_kind = parsed_ints[4];
    out->duration      = parsed_ints[5];
    out->resist_kind   = parsed_ints[6];
    out->effect_id     = parsed_ints[7];
    out->min_aptitude  = parsed_ints[8];
    out->decoded       = 1;

    if (count == ARC_MT_SPELL_COLS) {
        out->status = ARC_MT_OK;
        out->unmapped = 0;
        out->has_unmapped_extra = 0;
        out->extra_raw = NULL;
        out->extra_len = 0;
        return ARC_MT_OK;
    } else {
        out->status = ARC_MT_OK;
        out->has_unmapped_extra = 1;
        out->unmapped = 1;
        out->extra_raw = tok_starts[ARC_MT_SPELL_COLS];
        out->extra_len = (size_t)(end - tok_starts[ARC_MT_SPELL_COLS]);
        return ARC_MT_OK;
    }
}

/* --- ARC-21 (audit #4): fate store, skill rules & fail-closed pickers --- */

void arc_mt_fate_set(uint32_t *pending, int idx)
{
    if (!pending || idx < 0 || idx >= ARC_MT_FATE_CHOICES) return;
    *pending |= (uint32_t)1u << idx;
}

int arc_mt_fate_take(uint32_t *pending, int idx)
{
    if (!pending || idx < 0 || idx >= ARC_MT_FATE_CHOICES) return 0;
    uint32_t bit = (uint32_t)1u << idx;
    if (!(*pending & bit)) return 0;
    *pending &= ~bit;
    return 1;
}

int32_t arc_mt_skill_heal_amount(int heal_rank, int fate_crit)
{
    int r = fate_crit ? ARC_MT_SKILL_HEAL_MAX_RANK : heal_rank;
    if (r < 0) r = 0;
    if (r > ARC_MT_SKILL_HEAL_MAX_RANK) r = ARC_MT_SKILL_HEAL_MAX_RANK;
    return ARC_MT_SKILL_HEAL_BASE + ARC_MT_SKILL_HEAL_PER_RANK * r;
}

int arc_mt_skill_roll(uint64_t *prng, int rank, int fate_crit)
{
    if (rank < 1) return -1;
    if (fate_crit) return 2;
    uint64_t st = prng ? *prng : 0;
    if (st == 0) st = 0x415243323121ULL; /* fixed seed: determinism pins */
    uint32_t d20 = arc_mt_splitmix32(&st) % 20u;
    if (prng) *prng = st;
    if (d20 == 0u) return 2;
    if (d20 < 2u + (uint32_t)rank * 3u) return 1;
    return 0;
}

static int arc_mt_spell_row_in_domain(const arc_mt_spell *sp)
{
    return sp->fatigue_cost >= 0 && sp->fatigue_cost <= 1000 &&
           sp->maintain_cost >= 0 && sp->maintain_cost <= 1000 &&
           sp->target_kind >= ARC_MT_TARGET_SELF &&
           sp->target_kind <= ARC_MT_TARGET_LINE &&
           sp->range >= 0 && sp->range <= 64 &&
           sp->duration_kind >= ARC_MT_DUR_INSTANTANEOUS &&
           sp->duration_kind <= ARC_MT_DUR_PERMANENT &&
           sp->duration >= 0 &&
           sp->resist_kind >= ARC_MT_RESIST_NONE &&
           sp->resist_kind <= ARC_MT_RESIST_MAGIC &&
           sp->effect_id != 0;
}

int arc_mt_pick_spell_row(const arc_mes_entry *e, int32_t want_index,
                          arc_mt_spell *out)
{
    if (!e || !out || want_index < 1) return 0;
    arc_mt_spell sp;
    memset(&sp, 0, sizeof sp);
    if (arc_mt_parse_spell_entry(e, &sp) != ARC_MT_OK) return 0;
    if (!sp.decoded || sp.unmapped) return 0; /* unknown column: never guess */
    if (sp.spell_index != want_index || e->index != want_index) return 0;
    if (!arc_mt_spell_row_in_domain(&sp)) return 0;
    sp.raw_text = NULL;
    sp.raw_len = 0;
    sp.extra_raw = NULL;
    sp.extra_len = 0;
    *out = sp;
    return 1;
}

int arc_mt_pick_schematic_row(const arc_mes_entry *e, int32_t want_index,
                              arc_mt_schematic *out)
{
    if (!e || !out || want_index < 1) return 0;
    arc_mt_schematic sc;
    memset(&sc, 0, sizeof sc);
    if (arc_mt_parse_schematic_entry(e, &sc) != ARC_MT_OK) return 0;
    if (!sc.decoded || sc.unmapped) return 0;
    if (sc.schematic_index != want_index || e->index != want_index) return 0;
    /* real protos are positive (SA-04) — only a full positive triple
     * replaces the synthetic host foundations */
    if (sc.ingredient_a <= 0 || sc.ingredient_b <= 0 ||
        sc.result_proto <= 0) return 0;
    sc.raw_text = NULL;
    sc.raw_len = 0;
    *out = sc;
    return 1;
}

/* --- ARC-30: census-confirmed key-range pickers (spec §10.1) --- */

int arc_mt_pick_threshold_row(const arc_mes_entry *e, int32_t want_key,
                              int32_t *out)
{
    if (!e || !out || want_key < ARC_MT_THRESHOLD_FIRST_KEY ||
        want_key >= ARC_MT_THRESHOLD_FIRST_KEY + ARC_MT_THRESHOLD_COUNT)
        return 0;
    /* census §10.1: one signed scale threshold per line — arity exactly 1 */
    const char *p = e->text;
    const char *end = p + e->text_len;
    int32_t val = 0;
    int n = 0;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
            p++;
        if (p >= end) break;
        const char *tok = p;
        while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
            p++;
        if (n == 0) {
            if (!parse_int32(tok, (size_t)(p - tok), &val)) return 0;
        }
        n++;
    }
    if (n != 1) return 0;                 /* arity: exactly one threshold */
    if (e->index != want_key) return 0;   /* keyed under its census key   */
    if (val < ARC_MT_THRESHOLD_MIN || val > ARC_MT_THRESHOLD_MAX)
        return 0;                         /* §4 aptitude-axis domain      */
    *out = val;
    return 1;
}

int arc_mt_threshold_band(const int32_t *thresholds, size_t count,
                          int32_t aptitude, int is_tech_action)
{
    int opposing = (is_tech_action && aptitude > 0) ||
                   (!is_tech_action && aptitude < 0);
    if (!opposing) return 0;
    int64_t abs_apt = (aptitude < 0) ? -(int64_t)aptitude : (int64_t)aptitude;
    if (abs_apt > ARC_MT_THRESHOLD_MAX) abs_apt = ARC_MT_THRESHOLD_MAX;
    if (!thresholds || count == 0) return (int)abs_apt;

    int has_neg = 0;
    for (size_t i = 0; i < count; i++) {
        if (thresholds[i] < 0) { has_neg = 1; break; }
    }
    if (!has_neg) {
        int met = 0;
        for (size_t i = 0; i < count; i++) {
            if ((int64_t)thresholds[i] <= abs_apt) met++;
        }
        return (met * 100) / (int)count;
    }
    int side_n = 0;
    int met = 0;
    if (aptitude > 0) {
        for (size_t i = 0; i < count; i++) {
            if (thresholds[i] > 0) {
                side_n++;
                if (aptitude >= thresholds[i]) met++;
            }
        }
    } else {
        for (size_t i = 0; i < count; i++) {
            if (thresholds[i] < 0) {
                side_n++;
                if (aptitude <= thresholds[i]) met++;
            }
        }
    }
    return side_n > 0 ? (met * 100) / side_n : (int)abs_apt;
}

int arc_mt_pick_schematic_group(
    const arc_mes_entry *const entries[ARC_MT_SCHEM_GROUP_SIZE],
    int32_t group_base, arc_mt_schematic *out)
{
    if (!entries || !out) return 0;
    if (group_base % 10 != 0) return 0;   /* census mod-10 group framing  */
    if (group_base < ARC_MT_SCHEM_KEY_MIN ||
        group_base > ARC_MT_SCHEM_KEY_MAX - (ARC_MT_SCHEM_GROUP_SIZE - 1))
        return 0;
    arc_mt_schematic head;
    memset(&head, 0, sizeof head);
    for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++) {
        arc_mt_schematic ent;
        int32_t key = group_base + (int32_t)j;
        /* full per-entry strictness for ALL 7 rows (3-int arity, positive
         * protos, own-key match) — one bad member fails the whole group */
        if (!entries[j] ||
            !arc_mt_pick_schematic_row(entries[j], key, &ent))
            return 0;
        if (j == 0) head = ent;
    }
    *out = head;
    return 1;
}

int arc_mt_parse_schematic_entry(const arc_mes_entry *entry, arc_mt_schematic *out) {
    if (!entry || !out) return ARC_MT_EINVAL;
    memset(out, 0, sizeof(*out));
    out->schematic_index = entry->index;
    out->raw_text = entry->text;
    out->raw_len = entry->text_len;

    const char *p = entry->text;
    const char *end = p + entry->text_len;
    int32_t parsed_ints[3];
    int count = 0;
    int err = 0;

    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
            p++;
        }
        if (p >= end) break;
        const char *tok_start = p;
        while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            p++;
        }
        size_t tok_len = (size_t)(p - tok_start);

        if (count < 3) {
            if (!parse_int32(tok_start, tok_len, &parsed_ints[count])) {
                err = 1;
            }
            count++;
        } else {
            count++;
        }
    }

    if (err || count != 3) {
        out->status = ARC_MT_EARITY;
        out->decoded = 0;
        out->unmapped = 1;
        return ARC_MT_EARITY;
    }

    out->ingredient_a = parsed_ints[0];
    out->ingredient_b = parsed_ints[1];
    out->result_proto = parsed_ints[2];
    out->ints[0] = parsed_ints[0];
    out->ints[1] = parsed_ints[1];
    out->ints[2] = parsed_ints[2];
    out->status = ARC_MT_OK;
    out->decoded = 1;
    out->unmapped = 0;
    return ARC_MT_OK;
}

int arc_mt_write_mes_line(int32_t index, const char *raw_text, size_t raw_len,
                          char *buf, size_t cap) {
    if (!buf || (raw_len > 0 && !raw_text)) return ARC_MT_EINVAL;

    /* Format: {index}{raw_text}\n */
    char prefix[32];
    int pre_len = snprintf(prefix, sizeof(prefix), "{%d}{", (int)index);
    if (pre_len < 0) return ARC_MT_EINVAL;

    if (raw_len > SIZE_MAX - (size_t)pre_len - 3) return ARC_MT_ERANGE;
    size_t needed = (size_t)pre_len + raw_len + 2; /* 2 for "}\n" */
    if (cap < needed + 1) return ARC_MT_ERANGE;

    memcpy(buf, prefix, (size_t)pre_len);
    if (raw_len > 0) {
        memcpy(buf + pre_len, raw_text, raw_len);
    }
    buf[pre_len + raw_len] = '}';
    buf[pre_len + raw_len + 1] = '\n';
    buf[needed] = '\0';

    return ARC_MT_OK;
}

void arc_mt_state_init(arc_mt_state *st, int floor_policy, uint64_t prng_seed) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->floor_policy = floor_policy;
    st->prng_state = (prng_seed != 0) ? prng_seed : 0x12345678ULL;
}

/* --- ARC-10 (audit #4 part 2): learned tech schematics --------------------- */

int arc_mt_learn_schematic(arc_mt_state *st, int32_t schematic_index) {
    if (!st || schematic_index < 1 ||
        schematic_index > ARC_MT_KNOWN_SCHEMATICS_MAX) return ARC_MT_EINVAL;
    st->known_schematics[(size_t)(schematic_index - 1) / 8] |=
        (uint8_t)(1u << ((schematic_index - 1) % 8));
    return ARC_MT_OK;
}

int arc_mt_knows_schematic(const arc_mt_state *st, int32_t schematic_index) {
    if (!st || schematic_index < 1 ||
        schematic_index > ARC_MT_KNOWN_SCHEMATICS_MAX) return 0;
    return (st->known_schematics[(size_t)(schematic_index - 1) / 8] >>
            ((schematic_index - 1) % 8)) & 1;
}

int arc_mt_known_schematic_count(const arc_mt_state *st) {
    if (!st) return 0;
    int n = 0;
    for (size_t i = 0; i < ARC_MT_KNOWN_SCHEMATICS_BYTES; i++) {
        uint8_t b = st->known_schematics[i];
        while (b) { n += (b & 1u); b >>= 1; }
    }
    return n;
}

int arc_mt_pack_known_schematics(const arc_mt_state *st, uint8_t *buf,
                                 size_t cap, size_t *out_len) {
    if (!st || !buf || cap < ARC_MT_KNOWN_SCHEMATICS_BYTES) return ARC_MT_EINVAL;
    memcpy(buf, st->known_schematics, ARC_MT_KNOWN_SCHEMATICS_BYTES);
    if (out_len) *out_len = ARC_MT_KNOWN_SCHEMATICS_BYTES;
    return ARC_MT_OK;
}

int arc_mt_unpack_known_schematics(arc_mt_state *st, const uint8_t *buf,
                                   size_t len) {
    if (!st || !buf || len < ARC_MT_KNOWN_SCHEMATICS_BYTES) return ARC_MT_EINVAL;
    memcpy(st->known_schematics, buf, ARC_MT_KNOWN_SCHEMATICS_BYTES);
    return ARC_MT_OK;
}

int arc_mt_critter_add(arc_mt_state *st, uint32_t critter_id, int32_t initial_fatigue,
                       int32_t initial_aptitude) {
    if (!st) return ARC_MT_EINVAL;
    /* Check if already present */
    for (int i = 0; i < ARC_MT_MAX_CRITTERS; i++) {
        if (st->critters[i].alive && st->critters[i].critter_id == critter_id) {
            st->critters[i].fatigue = initial_fatigue;
            st->critters[i].aptitude = initial_aptitude;
            st->critters[i].collapsed = 0;
            return ARC_MT_OK;
        }
    }
    /* Find empty slot */
    for (int i = 0; i < ARC_MT_MAX_CRITTERS; i++) {
        if (!st->critters[i].alive) {
            memset(&st->critters[i], 0, sizeof(st->critters[i]));
            st->critters[i].critter_id = critter_id;
            st->critters[i].fatigue = initial_fatigue;
            st->critters[i].aptitude = initial_aptitude;
            st->critters[i].collapsed = 0;
            st->critters[i].alive = 1;
            return ARC_MT_OK;
        }
    }
    return ARC_MT_EFULL;
}

arc_mt_critter *arc_mt_critter_get(arc_mt_state *st, uint32_t critter_id) {
    if (!st) return NULL;
    for (int i = 0; i < ARC_MT_MAX_CRITTERS; i++) {
        if (st->critters[i].alive && st->critters[i].critter_id == critter_id) {
            return &st->critters[i];
        }
    }
    return NULL;
}

const arc_mt_critter *arc_mt_critter_get_const(const arc_mt_state *st, uint32_t critter_id) {
    if (!st) return NULL;
    for (int i = 0; i < ARC_MT_MAX_CRITTERS; i++) {
        if (st->critters[i].alive && st->critters[i].critter_id == critter_id) {
            return &st->critters[i];
        }
    }
    return NULL;
}

int arc_mt_cast_spell(arc_mt_state *st, uint32_t caster_id, uint32_t target_id,
                      const arc_mt_spell *spell, int free_cast, int unresistable,
                      arc_timeevent_queue *tq, uint64_t now_key) {
    if (!st || !spell) return ARC_MT_EINVAL;

    arc_mt_critter *caster = arc_mt_critter_get(st, caster_id);
    if (!caster) return ARC_MT_ENOENT;

    arc_mt_critter *target = arc_mt_critter_get(st, target_id);
    if (!target) return ARC_MT_ENOENT;

    /* 1. Fatigue cost deduction */
    int32_t cost = free_cast ? 0 : spell->fatigue_cost;
    if (cost > 0) {
        if (caster->fatigue < cost) {
            if (st->floor_policy == ARC_MT_FLOOR_BLOCK) {
                return ARC_MT_ENOFATIGUE;
            } else {
                caster->fatigue = 0;
                caster->collapsed = 1;
            }
        } else {
            caster->fatigue -= cost;
            if (caster->fatigue == 0 && st->floor_policy == ARC_MT_FLOOR_COLLAPSE) {
                caster->collapsed = 1;
            }
        }
    }

    /* 2. Resistance check */
    if (spell->resist_kind != 0 && !unresistable) {
        if (st->resist_hook) {
            int resisted = st->resist_hook(st->resist_user, caster_id, target_id,
                                          spell->resist_kind, &st->prng_state);
            if (resisted) return ARC_MT_EDENIED;
        } else if (target->resist_threshold > 0) {
            uint32_t roll = arc_mt_splitmix32(&st->prng_state) % 100;
            if ((int32_t)roll < target->resist_threshold) {
                return ARC_MT_EDENIED;
            }
        }
    }

    /* 3. Duration & effect application */
    if (spell->duration_kind == ARC_MT_DUR_INSTANTANEOUS) {
        return ARC_MT_OK;
    }

    if (spell->duration_kind == ARC_MT_DUR_TIMED) {
        arc_mt_effect eff;
        memset(&eff, 0, sizeof(eff));
        eff.effect_id = spell->effect_id;
        eff.spell_index = spell->spell_index;
        eff.caster_id = caster_id;
        eff.duration_kind = ARC_MT_DUR_TIMED;
        eff.active = 1;

        if (tq && spell->duration > 0) {
            uint8_t payload[8];
            payload[0] = (uint8_t)(target_id & 0xFF);
            payload[1] = (uint8_t)((target_id >> 8) & 0xFF);
            payload[2] = (uint8_t)((target_id >> 16) & 0xFF);
            payload[3] = (uint8_t)((target_id >> 24) & 0xFF);
            uint32_t eid = (uint32_t)spell->effect_id;
            payload[4] = (uint8_t)(eid & 0xFF);
            payload[5] = (uint8_t)((eid >> 8) & 0xFF);
            payload[6] = (uint8_t)((eid >> 16) & 0xFF);
            payload[7] = (uint8_t)((eid >> 24) & 0xFF);

            uint32_t handle = 0;
            uint64_t dur = (spell->duration > 0) ? (uint64_t)spell->duration : 0ULL;
            uint64_t fire_key = (now_key > UINT64_MAX - dur) ? UINT64_MAX : now_key + dur;
            int qrc = arc_timeevent_enqueue(tq, fire_key, ARC_TIMEEVENT_KIND_SPELL_EXPIRE,
                                           target_id, payload, sizeof(payload), &handle);
            if (qrc != ARC_TIMEEVENT_OK) return ARC_MT_EFULL;
            eff.timeevent_handle = handle;
        }

        int arc = arc_mt_add_effect(st, target_id, &eff);
        if (arc != ARC_MT_OK) {
            if (tq && eff.timeevent_handle != 0) {
                arc_timeevent_cancel_by_handle(tq, eff.timeevent_handle);
            }
            return arc;
        }
        return ARC_MT_OK;
    }

    if (spell->duration_kind == ARC_MT_DUR_MAINTAINED) {
        /* Add to caster maintained set */
        int slot = -1;
        for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
            if (!caster->maintained[i].active) {
                slot = i;
                break;
            }
        }
        if (slot < 0) return ARC_MT_EFULL;
        caster->maintained[slot].spell_index = spell->spell_index;
        caster->maintained[slot].target_id = target_id;
        caster->maintained[slot].maintain_cost = (spell->maintain_cost > 0) ? spell->maintain_cost : 0;
        caster->maintained[slot].effect_id = spell->effect_id;
        caster->maintained[slot].active = 1;

        /* Add effect to target */
        arc_mt_effect eff;
        memset(&eff, 0, sizeof(eff));
        eff.effect_id = spell->effect_id;
        eff.spell_index = spell->spell_index;
        eff.caster_id = caster_id;
        eff.duration_kind = ARC_MT_DUR_MAINTAINED;
        eff.active = 1;
        int rc = arc_mt_add_effect(st, target_id, &eff);
        if (rc != ARC_MT_OK) {
            memset(&caster->maintained[slot], 0, sizeof(caster->maintained[slot]));
            return rc;
        }
        return ARC_MT_OK;
    }

    if (spell->duration_kind == ARC_MT_DUR_PERMANENT) {
        arc_mt_effect eff;
        memset(&eff, 0, sizeof(eff));
        eff.effect_id = spell->effect_id;
        eff.spell_index = spell->spell_index;
        eff.caster_id = caster_id;
        eff.duration_kind = ARC_MT_DUR_PERMANENT;
        eff.active = 1;
        return arc_mt_add_effect(st, target_id, &eff);
    }

    return ARC_MT_OK;
}

int arc_mt_tick_maintained(arc_mt_state *st) {
    if (!st) return ARC_MT_EINVAL;

    for (int i = 0; i < ARC_MT_MAX_CRITTERS; i++) {
        arc_mt_critter *c = &st->critters[i];
        if (!c->alive) continue;

        for (int j = 0; j < ARC_MT_MAX_MAINTAINED; j++) {
            arc_mt_maintained *m = &c->maintained[j];
            if (!m->active) continue;

            int32_t cost = m->maintain_cost;
            if (cost <= 0) continue;
            int drop = 0;

            if (c->fatigue >= cost) {
                c->fatigue -= cost;
                if (c->fatigue == 0) {
                    drop = 1;
                    if (st->floor_policy == ARC_MT_FLOOR_COLLAPSE) {
                        c->collapsed = 1;
                    }
                }
            } else {
                c->fatigue = 0;
                drop = 1;
                if (st->floor_policy == ARC_MT_FLOOR_COLLAPSE) {
                    c->collapsed = 1;
                }
            }

            if (drop) {
                uint32_t tid = m->target_id;
                int32_t eid = m->effect_id;
                m->active = 0;
                arc_mt_remove_effect(st, tid, eid);
            }
        }
    }
    return ARC_MT_OK;
}

int arc_mt_stop_spell(arc_mt_state *st, uint32_t caster_id, int32_t spell_index) {
    if (!st) return ARC_MT_EINVAL;
    arc_mt_critter *c = arc_mt_critter_get(st, caster_id);
    if (!c) return ARC_MT_ENOENT;

    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (c->maintained[i].active && c->maintained[i].spell_index == spell_index) {
            uint32_t tid = c->maintained[i].target_id;
            int32_t eid = c->maintained[i].effect_id;
            c->maintained[i].active = 0;
            arc_mt_remove_effect(st, tid, eid);
            return ARC_MT_OK;
        }
    }
    return ARC_MT_ENOENT;
}

int arc_mt_add_effect(arc_mt_state *st, uint32_t target_id, const arc_mt_effect *eff) {
    if (!st || !eff) return ARC_MT_EINVAL;
    arc_mt_critter *t = arc_mt_critter_get(st, target_id);
    if (!t) return ARC_MT_ENOENT;

    /* Check if already exists with same effect_id */
    for (int i = 0; i < ARC_MT_MAX_EFFECTS; i++) {
        if (t->effects[i].active && t->effects[i].effect_id == eff->effect_id) {
            t->effects[i] = *eff;
            t->effects[i].active = 1;
            return ARC_MT_OK;
        }
    }
    /* Find free slot */
    for (int i = 0; i < ARC_MT_MAX_EFFECTS; i++) {
        if (!t->effects[i].active) {
            t->effects[i] = *eff;
            t->effects[i].active = 1;
            return ARC_MT_OK;
        }
    }
    return ARC_MT_EFULL;
}

int arc_mt_remove_effect(arc_mt_state *st, uint32_t target_id, int32_t effect_id) {
    if (!st) return ARC_MT_EINVAL;
    arc_mt_critter *t = arc_mt_critter_get(st, target_id);
    if (!t) return ARC_MT_ENOENT;

    for (int i = 0; i < ARC_MT_MAX_EFFECTS; i++) {
        if (t->effects[i].active && t->effects[i].effect_id == effect_id) {
            t->effects[i].active = 0;
            return ARC_MT_OK;
        }
    }
    return ARC_MT_ENOENT;
}

const arc_mt_effect *arc_mt_get_effect(const arc_mt_state *st, uint32_t target_id,
                                       int32_t effect_id) {
    const arc_mt_critter *t = arc_mt_critter_get_const(st, target_id);
    if (!t) return NULL;
    for (int i = 0; i < ARC_MT_MAX_EFFECTS; i++) {
        if (t->effects[i].active && t->effects[i].effect_id == effect_id) {
            return &t->effects[i];
        }
    }
    return NULL;
}

int arc_mt_has_effect(const arc_mt_state *st, uint32_t target_id, int32_t effect_id) {
    return arc_mt_get_effect(st, target_id, effect_id) != NULL ? 1 : 0;
}

int arc_mt_timeevent_handler(const arc_timeevent *ev, void *user) {
    arc_mt_state *st = (arc_mt_state *)user;
    if (!st || !ev) return ARC_MT_EINVAL;

    if (ev->kind == ARC_TIMEEVENT_KIND_SPELL_EXPIRE) {
        if (ev->payload_len < 8) return ARC_MT_EINVAL;
        uint32_t target_id = (uint32_t)ev->payload[0] |
                             ((uint32_t)ev->payload[1] << 8) |
                             ((uint32_t)ev->payload[2] << 16) |
                             ((uint32_t)ev->payload[3] << 24);
        int32_t effect_id = (int32_t)((uint32_t)ev->payload[4] |
                                     ((uint32_t)ev->payload[5] << 8) |
                                     ((uint32_t)ev->payload[6] << 16) |
                                     ((uint32_t)ev->payload[7] << 24));
        arc_mt_remove_effect(st, target_id, effect_id);
    }
    return 0;
}

int arc_mt_pack_effect(const arc_mt_effect *eff, uint8_t *buf, size_t cap, size_t *out_len) {
    if (!eff || !out_len) return ARC_MT_EINVAL;
    if (eff->raw_extra_len > ARC_MT_EFFECT_RAW_MAX) return ARC_MT_EINVAL;
    size_t needed = 24 + eff->raw_extra_len;
    *out_len = needed;
    if (!buf) return ARC_MT_OK;
    if (cap < needed) return ARC_MT_ERANGE;

    uint32_t v;
    v = (uint32_t)eff->effect_id;
    buf[0] = (uint8_t)(v & 0xFF); buf[1] = (uint8_t)((v >> 8) & 0xFF);
    buf[2] = (uint8_t)((v >> 16) & 0xFF); buf[3] = (uint8_t)((v >> 24) & 0xFF);

    v = (uint32_t)eff->spell_index;
    buf[4] = (uint8_t)(v & 0xFF); buf[5] = (uint8_t)((v >> 8) & 0xFF);
    buf[6] = (uint8_t)((v >> 16) & 0xFF); buf[7] = (uint8_t)((v >> 24) & 0xFF);

    v = eff->caster_id;
    buf[8] = (uint8_t)(v & 0xFF); buf[9] = (uint8_t)((v >> 8) & 0xFF);
    buf[10] = (uint8_t)((v >> 16) & 0xFF); buf[11] = (uint8_t)((v >> 24) & 0xFF);

    v = (uint32_t)eff->duration_kind;
    buf[12] = (uint8_t)(v & 0xFF); buf[13] = (uint8_t)((v >> 8) & 0xFF);
    buf[14] = (uint8_t)((v >> 16) & 0xFF); buf[15] = (uint8_t)((v >> 24) & 0xFF);

    v = eff->timeevent_handle;
    buf[16] = (uint8_t)(v & 0xFF); buf[17] = (uint8_t)((v >> 8) & 0xFF);
    buf[18] = (uint8_t)((v >> 16) & 0xFF); buf[19] = (uint8_t)((v >> 24) & 0xFF);

    v = (uint32_t)eff->raw_extra_len;
    buf[20] = (uint8_t)(v & 0xFF); buf[21] = (uint8_t)((v >> 8) & 0xFF);
    buf[22] = (uint8_t)((v >> 16) & 0xFF); buf[23] = (uint8_t)((v >> 24) & 0xFF);

    if (eff->raw_extra_len > 0) {
        memcpy(buf + 24, eff->raw_extra, eff->raw_extra_len);
    }
    return ARC_MT_OK;
}

int arc_mt_unpack_effect(arc_mt_effect *eff, const uint8_t *buf, size_t len) {
    if (!eff || !buf) return ARC_MT_EINVAL;
    if (len < 24) return ARC_MT_ERANGE;

    uint32_t extra_len = (uint32_t)buf[20] | ((uint32_t)buf[21] << 8) |
                         ((uint32_t)buf[22] << 16) | ((uint32_t)buf[23] << 24);
    if (extra_len > ARC_MT_EFFECT_RAW_MAX) return ARC_MT_ERANGE;
    if (len < 24 + extra_len) return ARC_MT_ERANGE;

    memset(eff, 0, sizeof(*eff));
    eff->effect_id = (int32_t)((uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
                               ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24));
    eff->spell_index = (int32_t)((uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
                                 ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24));
    eff->caster_id = (uint32_t)buf[8] | ((uint32_t)buf[9] << 8) |
                     ((uint32_t)buf[10] << 16) | ((uint32_t)buf[11] << 24);
    eff->duration_kind = (int32_t)((uint32_t)buf[12] | ((uint32_t)buf[13] << 8) |
                                   ((uint32_t)buf[14] << 16) | ((uint32_t)buf[15] << 24));
    eff->timeevent_handle = (uint32_t)buf[16] | ((uint32_t)buf[17] << 8) |
                            ((uint32_t)buf[18] << 16) | ((uint32_t)buf[19] << 24);

    eff->raw_extra_len = extra_len;
    if (extra_len > 0) {
        memcpy(eff->raw_extra, buf + 24, extra_len);
    }
    eff->active = 1;
    return ARC_MT_OK;
}

int arc_mt_adjust_aptitude(arc_mt_state *st, uint32_t critter_id, int is_magick,
                           const arc_mt_aptitude_config *cfg, int32_t *out_new_apt) {
    if (!st || !cfg) return ARC_MT_EINVAL;
    arc_mt_critter *c = arc_mt_critter_get(st, critter_id);
    if (!c) return ARC_MT_ENOENT;

    int32_t delta = is_magick ? cfg->magick_delta : cfg->tech_delta;
    int64_t val = (int64_t)c->aptitude + delta;
    if (val < cfg->apt_min) val = cfg->apt_min;
    if (val > cfg->apt_max) val = cfg->apt_max;
    c->aptitude = (int32_t)val;

    if (out_new_apt) *out_new_apt = c->aptitude;
    return ARC_MT_OK;
}

int32_t arc_mt_effective_aptitude(int32_t critter_aptitude, int32_t sector_adjustment,
                                  const arc_mt_aptitude_config *cfg) {
    int64_t val = (int64_t)critter_aptitude + sector_adjustment;
    if (cfg) {
        if (val < cfg->apt_min) val = cfg->apt_min;
        if (val > cfg->apt_max) val = cfg->apt_max;
    }
    if (val < INT32_MIN) val = INT32_MIN;
    if (val > INT32_MAX) val = INT32_MAX;
    return (int32_t)val;
}

uint32_t arc_mt_splitmix32(uint64_t *state) {
    uint64_t z = (*state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return (uint32_t)((z ^ (z >> 31)) & 0xffffffffULL);
}

int arc_mt_check_cross_penalty(int32_t aptitude, int is_tech_action,
                               arc_mt_penalty_curve_fn curve, void *user,
                               uint64_t *prng_state) {
    if (!prng_state) return 0;
    int chance = 0;
    if (curve) {
        chance = curve(user, aptitude, is_tech_action);
    } else {
        if (is_tech_action && aptitude > 0) {
            chance = (aptitude >= 100) ? 100 : aptitude;
        } else if (!is_tech_action && aptitude < 0) {
            chance = (aptitude <= -100) ? 100 : -aptitude;
        }
    }
    if (chance <= 0) return 0;
    if (chance >= 100) return 1;

    uint32_t roll = arc_mt_splitmix32(prng_state) % 100;
    return ((int)roll < chance) ? 1 : 0;
}

int arc_mt_preserve_object_payload(const uint8_t *src, size_t src_len,
                                   int has_container_boundary, size_t container_len,
                                   arc_pro_wire_resolver resolver, void *resolver_user,
                                   uint8_t *out_buf, size_t out_cap, size_t *out_len,
                                   int *out_is_opaque) {
    if (!src || !out_buf || !out_len) return ARC_MT_EINVAL;

    static const uint32_t accept[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
    arc_obj obj;
    int rc = arc_obj_parse(src, src_len, 0, accept, 2, resolver, resolver_user, &obj);
    (void)rc;

    if (obj.outcome == ARC_PRO_OK) {
        size_t needed = obj.end - obj.start;
        if (out_cap < needed) return ARC_MT_ERANGE;
        memcpy(out_buf, src + obj.start, needed);
        *out_len = needed;
        if (out_is_opaque) *out_is_opaque = 0;
        return ARC_MT_OK;
    }

    if (obj.outcome == ARC_PRO_UNKNOWN_BIT) {
        if (has_container_boundary) {
            if (container_len > src_len || out_cap < container_len) return ARC_MT_ERANGE;
            memcpy(out_buf, src, container_len);
            *out_len = container_len;
            if (out_is_opaque) *out_is_opaque = 1;
            return ARC_MT_OK;
        } else {
            if (out_is_opaque) *out_is_opaque = 0;
            return ARC_MT_ESTOP;
        }
    }

    return ARC_MT_EINVAL;
}

static int32_t get_item_proto(const arc_inv_world *w, int32_t item,
                              arc_mt_item_proto_fn proto_fn, void *proto_user) {
    if (proto_fn) return proto_fn(w, item, proto_user);
    size_t raw_len = 0;
    const uint8_t *raw = arc_inv_raw(w, item, &raw_len);
    if (raw && raw_len >= 4) {
        return (int32_t)((uint32_t)raw[0] | ((uint32_t)raw[1] << 8) |
                         ((uint32_t)raw[2] << 16) | ((uint32_t)raw[3] << 24));
    }
    return item;
}

int arc_mt_craft_schematic(arc_inv_world *w, int32_t crafter_handle,
                           const arc_mt_schematic *schem,
                           arc_mt_item_proto_fn proto_fn, void *proto_user,
                           int32_t *out_result_handle) {
    if (!w || !schem || !schem->decoded) return ARC_MT_EINVAL;
    if (!arc_inv_is_valid(w, crafter_handle)) return ARC_MT_ENOENT;

    size_t count = arc_inv_collection_count(w, crafter_handle);
    int32_t item_a = 0;
    int32_t item_b = 0;
    int same = (schem->ingredient_a == schem->ingredient_b);

    for (size_t i = 0; i < count; i++) {
        int32_t h = arc_inv_collection_at(w, crafter_handle, i);
        int32_t p = get_item_proto(w, h, proto_fn, proto_user);
        if (same) {
            if (p == schem->ingredient_a) {
                if (item_a == 0) item_a = h;
                else if (item_b == 0) item_b = h;
            }
        } else {
            if (p == schem->ingredient_a && item_a == 0) item_a = h;
            else if (p == schem->ingredient_b && item_b == 0) item_b = h;
        }
    }

    if (same && item_a != 0 && item_b == 0) {
        /* Check if item_a stack has quantity >= 2 */
        if (arc_inv_quantity(w, item_a) >= 2) {
            item_b = item_a;
        }
    }

    if (item_a == 0 || item_b == 0) return ARC_MT_ENOENT;

    /* Create and insert result item BEFORE consuming ingredients so failure is atomic */
    int32_t res = 0;
    int rc = arc_inv_new(w, ARC_ITEM_GENERIC, 0, &res);
    if (rc != ARC_INV_OK) return rc;

    uint32_t rp = (uint32_t)schem->result_proto;
    rc = arc_inv_set_raw(w, res, (const uint8_t *)&rp, sizeof(rp));
    if (rc != ARC_INV_OK) {
        arc_inv_destroy(w, res);
        return rc;
    }

    rc = arc_inv_insert(w, crafter_handle, res, 0);
    if (rc != ARC_INV_OK) {
        arc_inv_destroy(w, res);
        return rc;
    }

    /* Consume ingredients atomically only after successful creation & insertion */
    if (item_a == item_b) {
        int32_t q = arc_inv_quantity(w, item_a);
        if (q > 2) {
            arc_inv_set_quantity(w, item_a, q - 2);
        } else {
            arc_inv_remove(w, item_a);
            arc_inv_destroy(w, item_a);
        }
    } else {
        int32_t qa = arc_inv_quantity(w, item_a);
        if (qa > 1) {
            arc_inv_set_quantity(w, item_a, qa - 1);
        } else {
            arc_inv_remove(w, item_a);
            arc_inv_destroy(w, item_a);
        }

        int32_t qb = arc_inv_quantity(w, item_b);
        if (qb > 1) {
            arc_inv_set_quantity(w, item_b, qb - 1);
        } else {
            arc_inv_remove(w, item_b);
            arc_inv_destroy(w, item_b);
        }
    }

    if (out_result_handle) *out_result_handle = res;
    return ARC_MT_OK;
}

int arc_mt_craft_schematic_checked(arc_inv_world *w, int32_t crafter_handle,
                                   const arc_mt_schematic *schem,
                                   const arc_mt_state *st,
                                   int required_skill_rank, int crafter_skill_rank,
                                   arc_mt_item_proto_fn proto_fn, void *proto_user,
                                   int32_t *out_result_handle) {
    if (st) {
        /* Learned gate first: an unlearned schematic is refused before any
         * skill or ingredient bookkeeping runs (ARC-10).
         * arc_mt_knows_schematic is 0 for every unlearnable key (0,
         * negative, > MAX), so nonpositive indexes cannot slip past. */
        if (schem && !arc_mt_knows_schematic(st, schem->schematic_index)) {
            return ARC_MT_ENOTLEARNED;
        }
    }
    if (crafter_skill_rank < required_skill_rank) return ARC_MT_ESKILL;
    return arc_mt_craft_schematic(w, crafter_handle, schem, proto_fn,
                                  proto_user, out_result_handle);
}

void arc_mt_coop_init(arc_mt_coop *coop, uint32_t p1_pc, uint32_t p2_comp,
                      int turn_based, arc_coop_owned *gate) {
    if (!coop) return;
    memset(coop, 0, sizeof(*coop));
    coop->p1_pc_id = p1_pc;
    coop->p2_companion_id = p2_comp;
    coop->is_turn_based = turn_based;
    coop->current_turn_critter = p1_pc;
    coop->coop_gate = gate;
}

int arc_mt_coop_route(arc_mt_coop *coop, int player, uint32_t actor_critter_id,
                      arc_mt_action_kind action, arc_mt_origin origin) {
    if (!coop) return ARC_MT_EINVAL;

    /* Automatic simulation events are always permitted (T-MT-9) */
    if (origin == ARC_MT_ORIGIN_SIM) return ARC_MT_OK;

    if (player == ARC_COOP_OWNER_P2) {
        /* P2 may only act as their assigned companion */
        if (actor_critter_id != coop->p2_companion_id) {
            coop->denied_count++;
            return ARC_MT_EDENIED;
        }

        /* In Turn-Based mode, P2 may only act on the companion's turn */
        if (coop->is_turn_based && coop->current_turn_critter != coop->p2_companion_id) {
            coop->denied_count++;
            return ARC_MT_EDENIED;
        }

        /* Story spell purchases, dialogue choices & progression are P1-only */
        if (action == ARC_MT_ACTION_PROGRESSION_BUY || action == ARC_MT_ACTION_DIALOGUE_CHOICE) {
            coop->denied_count++;
            return ARC_MT_EDENIED;
        }

        /* If a story surface is currently open on the co-op gate, P2 is locked out */
        if (coop->coop_gate && coop->coop_gate->active_surface < ARC_COOP_CAT_COUNT) {
            coop->denied_count++;
            return ARC_MT_EDENIED;
        }

        return ARC_MT_OK;
    } else if (player == ARC_COOP_OWNER_P1) {
        /* In Turn-Based mode, P1 acting in combat must be P1's turn */
        if (coop->is_turn_based &&
            action != ARC_MT_ACTION_DIALOGUE_CHOICE &&
            action != ARC_MT_ACTION_PROGRESSION_BUY) {
            if (coop->current_turn_critter != actor_critter_id) {
                coop->denied_count++;
                return ARC_MT_EDENIED;
            }
        }
        return ARC_MT_OK;
    }

    return ARC_MT_EDENIED;
}

int arc_mt_coop_craft(arc_mt_coop *coop, int player, uint32_t crafter_id,
                      arc_inv_world *w, int32_t crafter_handle,
                      const arc_mt_schematic *schem,
                      arc_mt_item_proto_fn proto_fn, void *proto_user,
                      int32_t *out_result_handle) {
    if (!coop) return ARC_MT_EINVAL;

    int rc = arc_mt_coop_route(coop, player, crafter_id, ARC_MT_ACTION_CRAFT, ARC_MT_ORIGIN_PLAYER);
    if (rc != ARC_MT_OK) return rc;

    /* Preempt craft if story surface is open before commit */
    if (coop->coop_gate && coop->coop_gate->active_surface < ARC_COOP_CAT_COUNT) {
        coop->denied_count++;
        return ARC_MT_EDENIED;
    }

    return arc_mt_craft_schematic(w, crafter_handle, schem, proto_fn, proto_user, out_result_handle);
}

/* --- ARC-09 (audit #4 part 1): data-driven spell effects on combat actors -- */

/* Engine-derived side hostility: actors on opposite sides (party P1/P2 vs
 * AI) are hostile; same-side actors (incl. P1 vs P2 co-op partners) are
 * not. Deterministic, callback-free. */
static int mt_cb_hostile(const arc_combat_actor *a, const arc_combat_actor *b)
{
    if (!a || !b) return 0;
    if (a->controller == b->controller) return 0;
    if ((a->controller == ARC_COMBAT_CTRL_AI) != (b->controller == ARC_COMBAT_CTRL_AI)) {
        return 1;
    }
    return 0;
}

static const arc_mt_spell_fx *mt_fx_find(const arc_mt_spell_fx *tab, size_t n, int32_t id)
{
    if (!tab) return NULL;
    for (size_t i = 0; i < n; i++) {
        if (tab[i].effect_id == id) return &tab[i];
    }
    return NULL;
}

/* Drop one maintained hold: every sustained combat effect (or summon
 * actor) it created is removed BEFORE the hold deactivates, so a stopped
 * concentration never leaves a permanent buff behind — including holds
 * that landed on an entire area. */
static void mt_drop_maintained(arc_combat *cb, arc_mt_maintained *m)
{
    if (!m || !m->active) return;
    /* DAMAGE/HEAL links are TARGET actor ids (drain-tick victims/patients)
     * — never removed with the hold; BUFF links are effect ids, SUMMON
     * links are the summoned actor ids (both die with the hold). */
    if (cb && (m->fx_kind == (int)ARC_MT_FX_BUFF ||
               m->fx_kind == (int)ARC_MT_FX_SUMMON)) {
        for (uint32_t i = 0; i < m->link_n && i < 8u; i++) {
            if (m->fx_kind == (int)ARC_MT_FX_SUMMON) {
                (void)arc_combat_remove_actor(cb, m->link_ids[i]);
            } else if (m->link_ids[i] != 0) {
                (void)arc_combat_remove_effect(cb, m->link_ids[i]);
            }
        }
    }
    m->link_n = 0;
    m->active = 0;
}

/* Next grantable summon id, 0 when the dedicated space is retired
 * (exhausted at UINT32_MAX — permanently refused, never re-issued). */
static uint32_t mt_summon_next(arc_mt_state *mt)
{
    if (mt->next_summon_id == 0) mt->next_summon_id = ARC_MT_SUMMON_ID_BASE;
    if (mt->next_summon_id >= UINT32_MAX) {
        mt->next_summon_id = 1; /* retire permanently */
    }
    return mt->next_summon_id >= ARC_MT_SUMMON_ID_BASE ? mt->next_summon_id : 0u;
}

int arc_mt_cast_spell_on_combat(arc_combat *cb, arc_mt_state *mt,
                                uint32_t caster_id, uint32_t target_id,
                                int32_t caster_rank, const arc_mt_spell *spell,
                                const arc_mt_spell_fx *fx_table, size_t fx_count,
                                const uint32_t *area_targets, size_t area_count,
                                int free_cast, uint32_t *out_flags)
{
    if (!cb || !mt || !spell) return ARC_MT_EINVAL;
    if (out_flags) *out_flags = 0;

    arc_combat_actor *caster = arc_combat_get_actor(cb, caster_id);
    if (!caster || !caster->active) return ARC_MT_ENOENT;
    if (caster->dead || caster->unconscious) return ARC_MT_ESTATE;

    const arc_mt_spell_fx *fx = mt_fx_find(fx_table, fx_count, spell->effect_id);
    /* A spell whose effect row is missing cannot be cast at all — charging
     * fatigue for a silent no-op would be a pseudo-success. Explicit
     * utility spells carry an ARC_MT_FX_NONE row in the table. */
    if (!fx) return ARC_MT_ENOENT;

    /* 1. Maintained toggle: re-casting a held spell stops it (free). */
    if (spell->duration_kind == ARC_MT_DUR_MAINTAINED) {
        arc_mt_critter *mc = arc_mt_critter_get(mt, caster_id);
        if (mc) {
            for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
                if (mc->maintained[i].active &&
                    mc->maintained[i].spell_index == spell->spell_index) {
                    mt_drop_maintained(cb, &mc->maintained[i]);
                    if (out_flags) *out_flags |= ARC_MT_CAST_STOPPED;
                    return ARC_MT_OK;
                }
            }
        }
    }

    /* Rank sanity: spells know ranks 1..5; anything beyond a sane ceiling
     * is rejected instead of overflowing the magnitude maths below. */
    if (caster_rank < 1) caster_rank = 1;
    if (caster_rank > 255) return ARC_MT_EINVAL;

    /* 2. Summon id-space pre-check: an exhausted summon-id space must fail
     *    BEFORE any fatigue is spent (never charge for a cast that cannot
     *    land). Arena capacity is checked per resolved target in 3.6. */
    if (fx && fx->kind == ARC_MT_FX_SUMMON && mt_summon_next(mt) == 0u) {
        return ARC_MT_ENOENT;
    }

    /* 3. Target resolution & side-polarity validation (fail-closed). */
    uint32_t tgt[ARC_COMBAT_MAX_ACTORS];
    size_t tgt_n = 0;
    arc_mt_fx_kind fx_kind = fx ? fx->kind : ARC_MT_FX_NONE;
    int need_hostile = fx_kind == ARC_MT_FX_DAMAGE ||
                       fx_kind == ARC_MT_FX_CHARM ||
                       fx_kind == ARC_MT_FX_STUN ||
                       fx_kind == ARC_MT_FX_DISINTEGRATE;
    int check_polarity = fx_kind != ARC_MT_FX_NONE &&
                         fx_kind != ARC_MT_FX_UNLOCK &&
                         fx_kind != ARC_MT_FX_TELEPORT &&
                         fx_kind != ARC_MT_FX_DISPEL;
    int need_dead = fx_kind == ARC_MT_FX_RESURRECT;

    if (spell->target_kind == ARC_MT_TARGET_SELF) {
        if (target_id != 0 && target_id != caster_id) return ARC_MT_EINVAL;
        if (need_dead) return ARC_MT_ESTATE;
        if (need_hostile) return ARC_MT_EDENIED;
        tgt[tgt_n++] = caster_id;
    } else if (spell->target_kind == ARC_MT_TARGET_AREA) {
        if (!area_targets || area_count == 0) return ARC_MT_EINVAL;
        for (size_t i = 0; i < area_count && tgt_n < ARC_COMBAT_MAX_ACTORS; i++) {
            uint32_t tid = area_targets[i];
            arc_combat_actor *ta = arc_combat_get_actor(cb, tid);
            if (!ta || !ta->active || (ta->dead != 0) != need_dead) continue;
            if (check_polarity && mt_cb_hostile(caster, ta) != need_hostile) continue;
            int dup = 0; /* one candidate list entry per target — no double effect */
            for (size_t k = 0; k < tgt_n; k++) {
                if (tgt[k] == tid) { dup = 1; break; }
            }
            if (!dup) tgt[tgt_n++] = tid;
        }
    } else { /* SINGLE / POINT / LINE */
        if (target_id == 0) return ARC_MT_EINVAL;
        arc_combat_actor *ta = arc_combat_get_actor(cb, target_id);
        if (!ta || !ta->active) return ARC_MT_ENOENT;
        if ((ta->dead != 0) != need_dead) return ARC_MT_ESTATE;
        if (check_polarity && mt_cb_hostile(caster, ta) != need_hostile) {
            return ARC_MT_EDENIED;
        }
        if (spell->range > 0) { /* range gate on actor Chebyshev tile distance */
            int64_t rdx = (int64_t)ta->x - (int64_t)caster->x;
            int64_t rdy = (int64_t)ta->y - (int64_t)caster->y;
            if (rdx < 0) rdx = -rdx;
            if (rdy < 0) rdy = -rdy;
            int64_t rdist = (rdx > rdy) ? rdx : rdy;
            if (rdist > (int64_t)spell->range) return ARC_MT_ERANGE;
        }
        tgt[tgt_n++] = target_id;
    }

    /* Reject an area with no eligible targets before charging fatigue. */
    if (tgt_n == 0 && spell->target_kind == ARC_MT_TARGET_AREA) {
        return ARC_MT_ENOENT;
    }

    /* 3.5 Sustained-cast budgets: a maintained hold tracks at most 8 links
     *     (effect ids / summon actors), so an area beyond that budget is
     *     trimmed to its first targets — everything that lands stays
     *     managed. A summon cast needs ONE free actor slot per resolved
     *     target and refuses before any fatigue is spent. */
    if (spell->duration_kind == ARC_MT_DUR_MAINTAINED && fx &&
        (fx->kind == ARC_MT_FX_BUFF || fx->kind == ARC_MT_FX_SUMMON ||
         fx->kind == ARC_MT_FX_DAMAGE || fx->kind == ARC_MT_FX_HEAL_HP ||
         fx->kind == ARC_MT_FX_HEAL_FT) &&
        tgt_n > 8u) {
        tgt_n = 8u;
    }
    if (fx && fx->kind == ARC_MT_FX_SUMMON) {
        size_t need = tgt_n > 0 ? tgt_n : 1u;
        if ((size_t)arc_combat_actor_count(cb) + need >
            (size_t)ARC_COMBAT_MAX_ACTORS) {
            return ARC_MT_EFULL;
        }
        /* every grantable id must also be free — a collided or final
         * (UINT32_MAX, never granted) id would fail the registration AFTER
         * the fatigue was spent */
        uint32_t probe = mt_summon_next(mt);
        for (size_t i = 0; i < need; i++) {
            if (probe < ARC_MT_SUMMON_ID_BASE || probe >= UINT32_MAX ||
                arc_combat_get_actor_const(cb, probe)) {
                return ARC_MT_ENOENT;
            }
            probe++;
        }
    }

    /* Buff capacity pre-check: every target needs a free effect slot
     * BEFORE the cost is paid — a full effect bar must never charge for a
     * buff that cannot land. */
    if (fx && fx->kind == ARC_MT_FX_BUFF) {
        for (size_t i = 0; i < tgt_n; i++) {
            const arc_combat_actor *ta = arc_combat_get_actor_const(cb, tgt[i]);
            int free_slot = 0;
            if (ta) {
                for (int e = 0; e < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; e++) {
                    if (!ta->effects[e].active) { free_slot = 1; break; }
                }
            }
            if (!free_slot) return ARC_MT_EFULL;
        }
    }
    if (fx && fx->kind == ARC_MT_FX_DAMAGE &&
        (fx->dmg_type < 0 || fx->dmg_type >= ARC_COMBAT_MAX_DAMAGE_TYPES)) {
        return ARC_MT_EINVAL; /* unknown damage type would stop mid-cast */
    }

    /* 3.7 Maintained reservation: a hold slot (and its critter registry
     *     entry) must exist BEFORE the cost is paid — a sustained cast
     *     that cannot be tracked must never land as an orphan effect. */
    int mslot = -1;
    arc_mt_critter *mc = NULL;
    if (spell->duration_kind == ARC_MT_DUR_MAINTAINED && fx &&
        fx->kind != ARC_MT_FX_NONE) {
        mc = arc_mt_critter_get(mt, caster_id);
        if (!mc) {
            (void)arc_mt_critter_add(mt, caster_id, caster->fatigue, 0);
            mc = arc_mt_critter_get(mt, caster_id);
        }
        if (!mc) return ARC_MT_EFULL;
        for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
            if (!mc->maintained[i].active) { mslot = i; break; }
        }
        if (mslot < 0) return ARC_MT_EFULL; /* every hold slot busy */
    }

    int applied = 0;
    int collapsed = 0;
    int ko_sustain = 0; /* knocked out by paying to the last point: no NEW
                         * sustained effect / hold may be established (the
                         * caster is unconscious; instant effects of the
                         * paid cast still resolve in full)                   */
    uint32_t held_links[8];    /* sustained effect ids / summon actor ids of a
                                * maintained cast (area holds keep them all)  */
    uint32_t held_link_n = 0;

    /* 4. Fatigue cost — the combat actor is the single pool authority. */
    int32_t cost = free_cast ? 0 : spell->fatigue_cost;
    if (cost < 0) cost = 0;
    if (cost > 0) {
        if (caster->fatigue < cost) {
            if (mt->floor_policy != ARC_MT_FLOOR_COLLAPSE) {
                return ARC_MT_ENOFATIGUE;
            }
            caster->fatigue = 0;
            caster->unconscious = 1;
            collapsed = 1;
            if (out_flags) *out_flags |= ARC_MT_CAST_COLLAPSED;
            (void)arc_mt_break_concentration(cb, mt, caster_id);
        } else {
            caster->fatigue -= cost;
            if (caster->fatigue == 0) {
                /* an emptied pool knocks the caster out — the same rule the
                 * maintain tick enforces (0 fatigue == unconscious), so a
                 * last-breath cast cannot keep concentration holds alive */
                caster->unconscious = 1;
                ko_sustain = 1;
                /* the concentration break is DEFERRED to after the effect
                 * loop: breaking here could remove the very target the
                 * caster is paying this last point for (e.g. healing or
                 * buffing their own summon) — the paid cast resolves in
                 * full first, the caster's holds end afterwards. */
            }
        }
    }

    /* 5. Apply the data-driven effects to every resolved target. Only a
     *    cast the caster could NOT afford fizzles (COLLAPSE floor): the
     *    cost was forced (pool 0, unconscious, concentration broken), but
     *    a half-conscious cast sustains nothing. A cast paid to the last
     *    point (pool lands exactly at 0) still resolves in full — the
     *    caster simply drops afterwards. */
    /* rank-scaled magnitude (target-independent): DAMAGE holds re-apply it
     * on every paid drain tick, so it is captured for the hold too. */
    int64_t mag64 = (int64_t)fx->magnitude +
                    (int64_t)fx->per_rank * (int64_t)(caster_rank - 1);
    int32_t mag = mag64 > (int64_t)INT32_MAX
                      ? INT32_MAX
                      : (mag64 < 0 ? 0 : (int32_t)mag64);

    for (size_t i = 0; i < tgt_n; i++) {
        if (collapsed) break;
        uint32_t tid = tgt[i];
        if (!fx || fx->kind == ARC_MT_FX_NONE) {
            applied = 1; /* utility cast: validated, lands, changes nothing */
            continue;
        }

        arc_combat_actor *ta = arc_combat_get_actor(cb, tid);
        if (!ta) continue; /* an earlier concentration break removed a summon */
        uint32_t landed = 0;
        switch (fx->kind) {
        case ARC_MT_FX_DAMAGE: {
            /* resist_kind drives the resistance path: RESIST_NONE marks the
             * spell unresistable (no engine resist roll), RESIST_MAGIC
             * routes through the target's typed resist table. */
            int32_t dealt = 0;
            if (arc_combat_apply_damage(cb, caster_id, tid, fx->dmg_type,
                                        mag, 0, 0,
                                        spell->resist_kind == ARC_MT_RESIST_NONE,
                                        &dealt) == ARC_COMBAT_OK) {
                applied = 1;
                /* actually TAKING damage (not a zero-magnitude hit) ends the
                 * victim's held spells — engine-side rule, not just the app
                 * hook in main.c */
                if (dealt > 0) {
                    (void)arc_mt_break_concentration(cb, mt, tid);
                }
                /* a maintained DAMAGE hold keeps ticking on every target it
                 * landed on (area holds track them ALL, not just tgt[0]) */
                if (spell->duration_kind == ARC_MT_DUR_MAINTAINED &&
                    held_link_n < 8u) {
                    held_links[held_link_n++] = tid;
                }
            }
            break;
        }
        case ARC_MT_FX_HEAL_HP:
            if (arc_combat_heal_hp(cb, tid, mag) == ARC_COMBAT_OK) {
                applied = 1;
                /* a maintained heal keeps mending its targets on every
                 * paid tick — the links are TARGET ids (area heals keep
                 * them all), exactly like DAMAGE holds */
                if (spell->duration_kind == ARC_MT_DUR_MAINTAINED &&
                    held_link_n < 8u) {
                    held_links[held_link_n++] = tid;
                }
            }
            break;
        case ARC_MT_FX_HEAL_FT:
            if (arc_combat_heal_fatigue(cb, tid, mag) == ARC_COMBAT_OK) {
                applied = 1;
                if (spell->duration_kind == ARC_MT_DUR_MAINTAINED &&
                    held_link_n < 8u) {
                    held_links[held_link_n++] = tid;
                }
            }
            break;
        case ARC_MT_FX_BUFF: {
            /* an unconscious caster sustains nothing: a held buff without
             * its hold would linger forever as an orphaned effect */
            if (ko_sustain && spell->duration_kind == ARC_MT_DUR_MAINTAINED) {
                break;
            }
            uint32_t eid = 0;
            /* A MAINTAINED buff is hold-managed: it must not expire on its
             * own underneath an active hold (duration 0 would fire the
             * TimeEvent at once) — it lives until the hold drops it. Any
             * link removed by other means (dispel) kills the hold on the
             * next drain pass via mt_link_alive. TIMED/PERMANENT buffs
             * keep the data duration untouched. */
            uint32_t buff_dur =
                (spell->duration_kind == ARC_MT_DUR_MAINTAINED)
                    ? UINT32_MAX : fx->duration_ms;
            if (arc_combat_add_effect(cb, tid,
                                      fx->buff_to_hit ? ARC_COMBAT_EFFECT_BUFF_TOHIT
                                                      : ARC_COMBAT_EFFECT_BUFF_DMG,
                                      mag, fx->dmg_type, 0, buff_dur,
                                      &eid) == ARC_COMBAT_OK) {
                applied = 1;
                if (spell->duration_kind == ARC_MT_DUR_MAINTAINED &&
                    held_link_n < 8u && eid != 0) {
                    held_links[held_link_n++] = eid;
                }
            }
            break;
        }
        case ARC_MT_FX_SUMMON: {
            /* Pre-checked in step 2 (arena space + id space) so this grant
             * cannot fail after the fatigue was spent. An unconscious
             * caster sustains nothing: a held summon without its hold
             * would never be removed. */
            if (ko_sustain && spell->duration_kind == ARC_MT_DUR_MAINTAINED) {
                break;
            }
            uint32_t sid = mt_summon_next(mt);
            if (sid == 0u) break; /* retired space: fail-safe no-op */
            mt->next_summon_id++;
            int64_t shp64 = (int64_t)fx->summon_hp +
                            (int64_t)fx->per_rank * (int64_t)(caster_rank - 1);
            int32_t shp = shp64 > (int64_t)INT32_MAX
                              ? INT32_MAX
                              : (shp64 < 1 ? 1 : (int32_t)shp64);
            arc_combat_fighter_desc d;
            memset(&d, 0, sizeof d);
            d.controller = (caster->controller == ARC_COMBAT_CTRL_P2)
                               ? ARC_COMBAT_CTRL_P2
                               : ((caster->controller == ARC_COMBAT_CTRL_AI)
                                      ? ARC_COMBAT_CTRL_AI
                                      : ARC_COMBAT_CTRL_P1);
            d.speed       = 6;
            d.ap_refill   = 4;
            d.max_hp      = shp;
            d.hp          = shp;
            d.base_damage = fx->summon_dmg > 0 ? fx->summon_dmg : 1;
            d.xp_bounty   = 0; /* never farm XP off your own summon */
            arc_combat_actor a;
            if (arc_combat_actor_from_desc(&a, sid, "Summon", &d) == ARC_COMBAT_OK) {
                /* the summon appears at the resolved anchor target (SELF
                 * summons: the caster's position), never at a default */
                const arc_combat_actor *anchor =
                    arc_combat_get_actor_const(cb, tid);
                if (anchor) {
                    a.x = anchor->x;
                    a.y = anchor->y;
                }
                if (arc_combat_add_actor(cb, &a) == ARC_COMBAT_OK) {
                    applied = 1;
                    /* link only after a successful registration: a collided
                     * id must never end up in the drop list (it would remove
                     * the PRE-EXISTING actor on a later concentration
                     * break). */
                    if (spell->duration_kind == ARC_MT_DUR_MAINTAINED &&
                        held_link_n < 8u) {
                        held_links[held_link_n++] = sid;
                    }
                }
            }
            break;
        }
        case ARC_MT_FX_UNLOCK:
            landed = ARC_MT_CAST_UNLOCKED;
            break;
        case ARC_MT_FX_TELEPORT:
            landed = ARC_MT_CAST_TELEPORTED;
            break;
        case ARC_MT_FX_CHARM:
            ta->controller = caster->controller;
            (void)arc_mt_break_concentration(cb, mt, tid);
            landed = ARC_MT_CAST_CHARMED;
            break;
        case ARC_MT_FX_STUN:
            ta->unconscious = 1;
            ta->ap = 0;
            (void)arc_mt_break_concentration(cb, mt, tid);
            landed = ARC_MT_CAST_STUNNED;
            break;
        case ARC_MT_FX_INVIS:
            landed = ARC_MT_CAST_INVIS;
            break;
        case ARC_MT_FX_DISINTEGRATE:
            if (ta->invulnerable) {
                ta->hp = 1;
            } else {
                ta->hp = 0;
                ta->dead = 1;
                ta->unconscious = 0;
            }
            (void)arc_mt_break_concentration(cb, mt, tid);
            landed = ARC_MT_CAST_DISINTEGRATED;
            break;
        case ARC_MT_FX_RESURRECT: {
            int32_t max_hp = ta->max_hp > 0 ? ta->max_hp : 1;
            int32_t hp = mag > 0 ? mag : ta->max_hp / 2;
            ta->dead = 0;
            ta->unconscious = 0;
            ta->hp = hp < 1 ? 1 : (hp > max_hp ? max_hp : hp);
            if (ta->fatigue <= 0) {
                ta->fatigue = ta->max_fatigue > 1 ? ta->max_fatigue / 2 : 1;
            }
            landed = ARC_MT_CAST_RESURRECTED;
            break;
        }
        case ARC_MT_FX_DISPEL:
            for (int e = 0; e < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; e++) {
                if (ta->effects[e].active) {
                    (void)arc_combat_remove_effect(cb, ta->effects[e].id);
                }
            }
            (void)arc_mt_break_concentration(cb, mt, tid);
            landed = ARC_MT_CAST_DISPELLED;
            break;
        default:
            break;
        }
        if (landed) {
            applied = 1;
            if (out_flags) *out_flags |= landed;
        }
    }

    /* A self-targeted HEAL_FT paid to the last point can refill the very
     * pool it just emptied (the same rule the maintain tick applies): the
     * caster sustained themselves — no knockout, no concentration break,
     * and the hold may be established after all. A COLLAPSE cast never
     * revives (that floor forced an unaffordable payment). */
    if (ko_sustain && !collapsed && caster->fatigue > 0) {
        ko_sustain = 0;
        caster->unconscious = 0;
    }

    /* 6. Maintained bookkeeping into the slot reserved in step 3.6 (a
     *    collapsed caster holds nothing, and a cast that landed on no one
     *    — e.g. an empty area — never becomes a fatigue-draining hold). */
    if (mslot >= 0 && mc && !collapsed && !ko_sustain && applied) {
        mc->maintained[mslot].spell_index   = spell->spell_index;
        mc->maintained[mslot].target_id     = tgt_n > 0 ? tgt[0] : caster_id;
        mc->maintained[mslot].maintain_cost = spell->maintain_cost;
        mc->maintained[mslot].effect_id     = spell->effect_id;
        mc->maintained[mslot].link_n        = held_link_n;
        for (uint32_t li = 0; li < held_link_n && li < 8u; li++) {
            mc->maintained[mslot].link_ids[li] = held_links[li];
        }
        mc->maintained[mslot].fx_kind       = fx ? (int)fx->kind : 0;
        mc->maintained[mslot].magnitude     = mag;
        mc->maintained[mslot].dmg_type      = fx ? fx->dmg_type : 0;
        mc->maintained[mslot].no_resist =
            (spell->resist_kind == ARC_MT_RESIST_NONE) ? 1 : 0;
        mc->maintained[mslot].active        = 1;
    }

    /* deferred knockout break from step 4: existing holds (and their
     * sustained summons/effects) end only AFTER the paid cast resolved —
     * an unconscious caster concentrates on nothing, but what they paid
     * for still lands. */
    if (ko_sustain) {
        (void)arc_mt_break_concentration(cb, mt, caster_id);
    }

    if (out_flags && applied) *out_flags |= ARC_MT_CAST_APPLIED;
    return ARC_MT_OK;
}

/* A hold may only keep draining while it still sustains something: every
 * linked effect id must still sit in some actor's effect bar, every linked
 * summon actor can sustain the hold while alive. Holds without artifacts
 * continue draining. Returns 1 while the hold is alive. */
static int mt_link_alive(const arc_combat *cb, const arc_mt_maintained *m)
{
    if (m->link_n == 0) return 1;
    if (m->fx_kind != (int)ARC_MT_FX_BUFF &&
        m->fx_kind != (int)ARC_MT_FX_SUMMON) return 1;
    for (uint32_t i = 0; i < m->link_n && i < 8u; i++) {
        if (m->fx_kind == (int)ARC_MT_FX_SUMMON) {
            const arc_combat_actor *la =
                arc_combat_get_actor_const(cb, m->link_ids[i]);
            /* a slain summon that is still registered sustains nothing */
            if (la && la->active && !la->dead) return 1;
        } else if (m->link_ids[i] != 0) {
            for (uint32_t ai = 0; ai < ARC_COMBAT_MAX_ACTORS; ai++) {
                const arc_combat_actor *a = &cb->actors[ai];
                if (!a->active) continue;
                for (int e = 0; e < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; e++) {
                    if (a->effects[e].active &&
                        a->effects[e].id == m->link_ids[i]) {
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

/* One drain pass over every held spell — worth exactly one campaign
 * second (extracted so the tick wrapper can gate it on real elapsed
 * time). */
static int mt_drain_pass(arc_combat *cb, arc_mt_state *mt)
{
    int drained = 0;
    for (int i = 0; i < ARC_MT_MAX_CRITTERS; i++) {
        arc_mt_critter *c = &mt->critters[i];
        if (!c->alive) continue;
        arc_combat_actor *a = arc_combat_get_actor(cb, c->critter_id);
        if (!a || !a->active || a->dead || a->unconscious) {
            /* gone, dead, or knocked out: concentration ends */
            (void)arc_mt_break_concentration(cb, mt, c->critter_id);
            continue;
        }
        for (int j = 0; j < ARC_MT_MAX_MAINTAINED; j++) {
            arc_mt_maintained *m = &c->maintained[j];
            if (!m->active) continue;
            /* A DAMAGE hold keeps hurting the targets it landed on, a HEAL
             * hold keeps mending them (an area hold tracks them ALL, not
             * just its first target): collect the valid tick targets. Once
             * every one of them is gone (dead / removed — or, for heals,
             * fully topped up) the hold ends instead of draining fatigue
             * for nothing. */
            uint32_t dmg_t[8];
            uint32_t dmg_n = 0;
            int tick_kind = (m->fx_kind == (int)ARC_MT_FX_DAMAGE ||
                             m->fx_kind == (int)ARC_MT_FX_HEAL_HP ||
                             m->fx_kind == (int)ARC_MT_FX_HEAL_FT);
            if (tick_kind) {
                const uint32_t *ids = (m->link_n > 0) ? m->link_ids
                                                      : &m->target_id;
                uint32_t idn = (m->link_n > 0) ? m->link_n : 1u;
                for (uint32_t li = 0; li < idn && li < 8u && dmg_n < 8u;
                     li++) {
                    const arc_combat_actor *ta =
                        arc_combat_get_actor_const(cb, ids[li]);
                    if (!ta || !ta->active || ta->dead) continue;
                    /* heal ticks need a WOUNDED patient: mending a full
                     * pool is no effect, so topped-up targets invalidate
                     * their link (the hold ends when all are full) */
                    if (m->fx_kind == (int)ARC_MT_FX_HEAL_HP &&
                        ta->hp >= ta->max_hp) continue;
                    if (m->fx_kind == (int)ARC_MT_FX_HEAL_FT &&
                        ta->fatigue >= ta->max_fatigue) continue;
                    dmg_t[dmg_n++] = ids[li];
                }
                if (dmg_n == 0) {
                    mt_drop_maintained(cb, m);
                    continue;
                }
            }
            /* every sustained link gone (expired externally / dispelled /
             * summon slain): the hold dies with its last link instead of
             * draining fatigue for effects that no longer exist */
            if (!mt_link_alive(cb, m)) {
                mt_drop_maintained(cb, m);
                continue;
            }
            int ko_now = 0;
            if (m->maintain_cost > 0) {
                if (a->fatigue >= m->maintain_cost) {
                    a->fatigue -= (int32_t)m->maintain_cost;
                    drained++;
                    if (a->fatigue == 0) ko_now = 1;
                } else {
                    a->fatigue = 0;
                    a->unconscious = 1;
                    (void)arc_mt_break_concentration(cb, mt, c->critter_id);
                    break; /* unpayable: no tick for an unpaid hold */
                }
            }
            /* the effect tick itself: every valid target takes the
             * rank-scaled damage / heal — paid or free. A
             * zero-maintain-cost hold neither drains fatigue nor risks
             * knockout, but its effect still ticks. Dealt damage breaks
             * the victim's own concentration. A drain paid to the LAST
             * point delivers its tick first; the knockout follows. */
            for (uint32_t di = 0; di < dmg_n; di++) {
                if (m->fx_kind == (int)ARC_MT_FX_DAMAGE) {
                    int32_t dealt = 0;
                    if (arc_combat_apply_damage(cb, c->critter_id, dmg_t[di],
                                                m->dmg_type, m->magnitude,
                                                0, 0, m->no_resist,
                                                &dealt) == ARC_COMBAT_OK &&
                        dealt > 0) {
                        (void)arc_mt_break_concentration(cb, mt, dmg_t[di]);
                    }
                } else if (m->fx_kind == (int)ARC_MT_FX_HEAL_HP) {
                    (void)arc_combat_heal_hp(cb, dmg_t[di], m->magnitude);
                } else if (m->fx_kind == (int)ARC_MT_FX_HEAL_FT) {
                    (void)arc_combat_heal_fatigue(cb, dmg_t[di], m->magnitude);
                }
            }
            if (ko_now && a->fatigue <= 0) {
                /* an empty pool knocks the caster out: EVERY hold ends
                 * immediately — including zero-cost ones (they would
                 * otherwise linger on an unconscious caster and keep
                 * ticking damage). The pool is re-checked AFTER the tick:
                 * a self-targeted HEAL_FT hold can refill the very pool it
                 * just emptied — the caster sustained themselves and
                 * stays conscious (holds included). */
                a->unconscious = 1;
                (void)arc_mt_break_concentration(cb, mt, c->critter_id);
                break;
            }
        }
    }
    return drained;
}

int arc_mt_combat_tick_maintained(arc_combat *cb, arc_mt_state *mt,
                                  uint32_t elapsed_ms)
{
    if (!cb || !mt) return ARC_MT_EINVAL;
    /* One drain per FULL campaign second, independent of the caller's
     * logic-tick length: the accumulator converts any cadence (10 ms live
     * tick, 16 ms replay tick, one-second hosts) into the per-second rule
     * — a 10 ms tick must not drain 100x per second. */
    uint64_t acc = (uint64_t)mt->drain_accum_ms + elapsed_ms;
    int drained = 0;
    while (acc >= 1000u) {
        acc -= 1000u;
        drained += mt_drain_pass(cb, mt);
    }
    mt->drain_accum_ms = (uint32_t)acc;
    return drained;
}

int arc_mt_break_concentration(arc_combat *cb, arc_mt_state *mt, uint32_t caster_id)
{
    if (!mt) return ARC_MT_EINVAL;
    arc_mt_critter *c = arc_mt_critter_get(mt, caster_id);
    if (!c) return ARC_MT_ENOENT;
    int dropped = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (c->maintained[i].active) {
            mt_drop_maintained(cb, &c->maintained[i]);
            dropped++;
        }
    }
    return dropped;
}

int arc_mt_combat_stop_spell(arc_combat *cb, arc_mt_state *mt,
                             uint32_t caster_id, int32_t spell_index)
{
    if (!mt) return ARC_MT_EINVAL;
    arc_mt_critter *c = arc_mt_critter_get(mt, caster_id);
    if (!c) return ARC_MT_ENOENT;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (c->maintained[i].active &&
            c->maintained[i].spell_index == spell_index) {
            mt_drop_maintained(cb, &c->maintained[i]);
            return ARC_MT_OK;
        }
    }
    return ARC_MT_ENOENT;
}

int arc_mt_break_all_concentration(arc_mt_state *mt)
{
    if (!mt) return ARC_MT_EINVAL;
    int dropped = 0;
    for (int i = 0; i < ARC_MT_MAX_CRITTERS; i++) {
        arc_mt_critter *c = &mt->critters[i];
        if (!c->alive) continue;
        for (int j = 0; j < ARC_MT_MAX_MAINTAINED; j++) {
            if (c->maintained[j].active) {
                /* cb deliberately NULL: the caller just reset the arena,
                 * so every sustained link (timed effect / summon actor)
                 * died with the removed actors — the hold itself must go
                 * before it drains fatigue for effects that no longer
                 * exist. */
                mt_drop_maintained(NULL, &c->maintained[j]);
                dropped++;
            }
        }
    }
    return dropped;
}
