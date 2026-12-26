/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ScriptArray attachment probe tooling implementation (B-089, D-091). */
#include "fmt/scrlink.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/rdle.h"

static int cmp_i32(const void *a, const void *b)
{
    int32_t va = *(const int32_t *)a;
    int32_t vb = *(const int32_t *)b;
    return (va > vb) - (va < vb);
}

static int cmp_hist_entry(const void *a, const void *b)
{
    uint32_t va = ((const arc_scrlink_hist_entry *)a)->val;
    uint32_t vb = ((const arc_scrlink_hist_entry *)b)->val;
    return (va > vb) - (va < vb);
}

static int cmp_crosstab_entry(const void *a, const void *b)
{
    const arc_scrlink_crosstab_entry *ea = (const arc_scrlink_crosstab_entry *)a;
    const arc_scrlink_crosstab_entry *eb = (const arc_scrlink_crosstab_entry *)b;
    if (ea->len != eb->len) {
        return (ea->len > eb->len) - (ea->len < eb->len);
    }
    return (ea->object_type > eb->object_type) - (ea->object_type < eb->object_type);
}

static int arc_scrlink_u32_set_add(arc_scrlink_u32_set *set, uint32_t val)
{
    if (!set) { return 0; }
    for (size_t i = 0; i < set->count; i++) {
        if (set->items[i] == val) { return 0; }
    }
    if (set->count == set->cap) {
        size_t ncap = set->cap ? set->cap * 2 : 16;
        uint32_t *p = realloc(set->items, ncap * sizeof *p);
        if (!p) { return -1; }
        set->items = p;
        set->cap = ncap;
    }
    set->items[set->count++] = val;
    return 1;
}

static void u32_set_free(arc_scrlink_u32_set *set)
{
    if (!set) { return; }
    free(set->items);
    set->items = NULL;
    set->count = set->cap = 0;
}

static void hist_add(arc_scrlink_hist *h, uint32_t val)
{
    /* Bucket large ranges (> 128) into buckets of 64 */
    uint32_t bucket = (val <= 128) ? val : (129 + ((val - 129) / 64) * 64);
    for (size_t i = 0; i < h->count; i++) {
        if (h->entries[i].val == bucket) {
            h->entries[i].count++;
            return;
        }
    }
    if (h->count == h->cap) {
        size_t ncap = h->cap ? h->cap * 2 : 16;
        arc_scrlink_hist_entry *ne = realloc(h->entries, ncap * sizeof *ne);
        if (!ne) { return; }
        h->entries = ne;
        h->cap = ncap;
    }
    h->entries[h->count].val = bucket;
    h->entries[h->count].count = 1;
    h->count++;
}

static void crosstab_add(arc_scrlink_crosstab *ct, uint32_t len, uint32_t type)
{
    uint32_t bucket_len = (len <= 128) ? len : (129 + ((len - 129) / 64) * 64);
    for (size_t i = 0; i < ct->count; i++) {
        if (ct->entries[i].len == bucket_len && ct->entries[i].object_type == type) {
            ct->entries[i].count++;
            return;
        }
    }
    if (ct->count == ct->cap) {
        size_t ncap = ct->cap ? ct->cap * 2 : 32;
        arc_scrlink_crosstab_entry *ne = realloc(ct->entries, ncap * sizeof *ne);
        if (!ne) { return; }
        ct->entries = ne;
        ct->cap = ncap;
    }
    ct->entries[ct->count].len = bucket_len;
    ct->entries[ct->count].object_type = type;
    ct->entries[ct->count].count = 1;
    ct->count++;
}

void arc_scrlink_init(arc_scrlink_state *st)
{
    if (!st) { return; }
    memset(st, 0, sizeof *st);
}

void arc_scrlink_free(arc_scrlink_state *st)
{
    if (!st) { return; }
    free(st->array_len_hist.entries);
    free(st->crosstab.entries);
    free(st->resolved_scripts.ids);
    u32_set_free(&st->unresolved_script_ids);
    for (size_t i = 0; i < ARC_SCRLINK_MAX_POS; i++) {
        u32_set_free(&st->pos_stats[i].counters_distinct);
        u32_set_free(&st->pos_stats[i].flags_distinct);
    }
    memset(st, 0, sizeof *st);
}

int arc_scrlink_add_resolved_script(arc_scrlink_state *st, int32_t script_id)
{
    if (!st) { return -1; }
    arc_scrlink_scr_set *set = &st->resolved_scripts;
    if (set->count == set->cap) {
        size_t ncap = set->cap ? set->cap * 2 : 64;
        int32_t *p = realloc(set->ids, ncap * sizeof *p);
        if (!p) { return -1; }
        set->ids = p;
        set->cap = ncap;
    }
    set->ids[set->count++] = script_id;
    set->is_sorted = 0;
    return 0;
}

void arc_scrlink_sort_resolved_scripts(arc_scrlink_state *st)
{
    if (!st) { return; }
    arc_scrlink_scr_set *set = &st->resolved_scripts;
    if (set->count < 2) {
        set->is_sorted = 1;
        return;
    }
    qsort(set->ids, set->count, sizeof(int32_t), cmp_i32);
    size_t w = 0;
    for (size_t r = 0; r < set->count; r++) {
        if (w == 0 || set->ids[r] != set->ids[w - 1]) {
            set->ids[w++] = set->ids[r];
        }
    }
    set->count = w;
    set->is_sorted = 1;
}

int arc_scrlink_has_resolved_script(const arc_scrlink_state *st, int32_t script_id)
{
    if (!st) { return 0; }
    const arc_scrlink_scr_set *set = &st->resolved_scripts;
    if (!set->is_sorted || set->count == 0) { return 0; }
    return bsearch(&script_id, set->ids, set->count, sizeof(int32_t), cmp_i32) != NULL;
}

int arc_scrlink_parse_scr_id(const char *path, int32_t *out_id)
{
    if (!path || !out_id) { return 0; }
    const char *b = strrchr(path, '\\');
    const char *b2 = strrchr(path, '/');
    if (b2 && (!b || b2 > b)) { b = b2; }
    b = b ? b + 1 : path;

    while (*b && *b == ' ') { b++; }
    if (!isdigit((unsigned char)*b)) {
        if (*b == 's' || *b == 'S') {
            const char *p = b + 1;
            if (*p == 'c' || *p == 'C') { p++; }
            if (*p == 'r' || *p == 'R') { p++; }
            if (*p == '_' || *p == '-') { p++; }
            if (isdigit((unsigned char)*p)) { b = p; }
        }
    }
    if (!isdigit((unsigned char)*b)) { return 0; }
    char *end = NULL;
    errno = 0;
    long val = strtol(b, &end, 10);
    if (errno != 0 || end == b || val < 0 || val > INT32_MAX) { return 0; }
    *out_id = (int32_t)val;
    return 1;
}

void arc_scrlink_add_object(arc_scrlink_state *st,
                            arc_scrlink_container container,
                            const arc_obj *obj,
                            const uint8_t *buf,
                            size_t buflen)
{
    if (!st || (unsigned)container >= ARC_SCRLINK_CONTAINER_COUNT || !obj) {
        return;
    }

    st->scanned[container]++;
    st->scanned_total++;

    /* Check if object body decode stopped before bit 31 (ScriptArray) */
    int stopped_before = 0;
    if (obj->outcome == ARC_PRO_BAD_HEADER) {
        stopped_before = 1;
    } else if ((obj->outcome == ARC_PRO_UNKNOWN_BIT ||
                obj->outcome == ARC_PRO_TRUNCATED ||
                obj->outcome == ARC_PRO_INVALID) &&
               obj->stopped_bit <= 31) {
        stopped_before = 1;
    }

    if (stopped_before) {
        st->stopped_before_script_array[container]++;
        st->stopped_before_script_array_total++;
        return;
    }

    /* Locate ScriptArray property (bit 31) */
    const arc_pro_prop *sp = NULL;
    for (size_t i = 0; i < obj->prop_count; i++) {
        if (obj->props[i].bit == 31) {
            sp = &obj->props[i];
            break;
        }
    }

    if (!sp || !sp->present) {
        st->script_array_absent++;
        return;
    }

    /* Validate ScriptArray property BEFORE incrementing script_array_present/histograms */
    int32_t count = sp->v.arr.count;
    if (sp->type != ARC_PRO_WT_SCRIPT_ARRAY ||
        sp->v.arr.size != 12 ||
        count < 0 ||
        !buf ||
        sp->off > buflen ||
        sp->len > buflen - sp->off ||
        sp->len < 13 ||
        (size_t)count > (sp->len - 13) / 12) {
        st->script_array_malformed++;
        return;
    }

    st->script_array_present++;
    st->script_array_present_by_container[container]++;

    hist_add(&st->array_len_hist, (uint32_t)count);
    crosstab_add(&st->crosstab, (uint32_t)count, obj->object_type);

    if (count == 0) { return; }

    for (size_t j = 0; j < (size_t)count; j++) {
        const uint8_t *elem = buf + sp->off + 13 + j * 12;
        uint32_t counters  = arc_rd_u32(elem + 0);
        int32_t  flags     = arc_rd_i32(elem + 4);
        int32_t  script_id = arc_rd_i32(elem + 8);

        if (script_id != 0) {
            st->script_refs_checked++;
            if (j < ARC_SCRLINK_MAX_SAP) {
                st->sap_nonzero_script[j]++;
            } else {
                st->sap_nonzero_script_over_35++;
            }
            if (!arc_scrlink_has_resolved_script(st, script_id)) {
                st->unresolved_script_refs++;
                arc_scrlink_u32_set_add(&st->unresolved_script_ids, (uint32_t)script_id);
            }
        }

        if (j < ARC_SCRLINK_MAX_POS) {
            arc_scrlink_pos_stat *ps = &st->pos_stats[j];
            ps->elem_count++;
            if (counters == 0) { ps->counters_zero++; }
            else { ps->counters_nonzero++; }
            arc_scrlink_u32_set_add(&ps->counters_distinct, counters);

            if (flags == 0) { ps->flags_zero++; }
            else { ps->flags_nonzero++; }
            arc_scrlink_u32_set_add(&ps->flags_distinct, (uint32_t)flags);
        } else {
            st->pos_over_max++;
        }
    }
}

void arc_scrlink_print(const arc_scrlink_state *st, FILE *out)
{
    if (!st || !out) { return; }

    /* 1. objects scanned per container kind */
    fprintf(out, "probe scrlink: scanned objects pro=%llu mob=%llu sec=%llu total=%llu\n",
            (unsigned long long)st->scanned[ARC_SCRLINK_CONTAINER_PRO],
            (unsigned long long)st->scanned[ARC_SCRLINK_CONTAINER_MOB],
            (unsigned long long)st->scanned[ARC_SCRLINK_CONTAINER_SEC],
            (unsigned long long)st->scanned_total);

    /* 2. objects whose body decode stopped before ScriptArray bit */
    fprintf(out, "probe scrlink: stopped before ScriptArray bit pro=%llu mob=%llu sec=%llu total=%llu\n",
            (unsigned long long)st->stopped_before_script_array[ARC_SCRLINK_CONTAINER_PRO],
            (unsigned long long)st->stopped_before_script_array[ARC_SCRLINK_CONTAINER_MOB],
            (unsigned long long)st->stopped_before_script_array[ARC_SCRLINK_CONTAINER_SEC],
            (unsigned long long)st->stopped_before_script_array_total);

    /* 3. objects with ScriptArray present */
    fprintf(out, "probe scrlink: ScriptArray present=%llu (pro=%llu mob=%llu sec=%llu) absent=%llu malformed=%llu\n",
            (unsigned long long)st->script_array_present,
            (unsigned long long)st->script_array_present_by_container[ARC_SCRLINK_CONTAINER_PRO],
            (unsigned long long)st->script_array_present_by_container[ARC_SCRLINK_CONTAINER_MOB],
            (unsigned long long)st->script_array_present_by_container[ARC_SCRLINK_CONTAINER_SEC],
            (unsigned long long)st->script_array_absent,
            (unsigned long long)st->script_array_malformed);

    /* 4. histogram of array length */
    if (st->array_len_hist.count > 1) {
        qsort(st->array_len_hist.entries, st->array_len_hist.count,
              sizeof(arc_scrlink_hist_entry), cmp_hist_entry);
    }
    fprintf(out, "probe scrlink: array_length histogram (len=count):");
    for (size_t i = 0; i < st->array_len_hist.count; i++) {
        uint32_t val = st->array_len_hist.entries[i].val;
        uint64_t cnt = st->array_len_hist.entries[i].count;
        if (val <= 128) {
            fprintf(out, " %u=%llu", val, (unsigned long long)cnt);
        } else {
            fprintf(out, " [%u..%u]=%llu", val, val + 63, (unsigned long long)cnt);
        }
    }
    fprintf(out, "\n");

    /* 5. per-attachment-point-index presence of nonzero script_id */
    fprintf(out, "probe scrlink: SAP nonzero script_id (index=count):");
    for (unsigned i = 0; i < ARC_SCRLINK_MAX_SAP; i++) {
        fprintf(out, " %u=%llu", i, (unsigned long long)st->sap_nonzero_script[i]);
    }
    if (st->sap_nonzero_script_over_35) {
        fprintf(out, " over_35=%llu", (unsigned long long)st->sap_nonzero_script_over_35);
    }
    fprintf(out, "\n");

    /* 6. count of script_id values with no matching .scr in the resolved set */
    fprintf(out, "probe scrlink: unresolved_scripts: refs_checked=%llu unresolved_refs=%llu unresolved_distinct=%llu\n",
            (unsigned long long)st->script_refs_checked,
            (unsigned long long)st->unresolved_script_refs,
            (unsigned long long)st->unresolved_script_ids.count);

    /* 7. distinct-value/zero counts of counters and flags per element position */
    fprintf(out, "probe scrlink: element_position_counters_flags (pos=total,counters_zero,counters_distinct,flags_zero,flags_distinct):");
    for (unsigned i = 0; i < ARC_SCRLINK_MAX_POS; i++) {
        const arc_scrlink_pos_stat *ps = &st->pos_stats[i];
        if (ps->elem_count > 0) {
            fprintf(out, " %u=(%llu,%llu,%llu,%llu,%llu)",
                    i,
                    (unsigned long long)ps->elem_count,
                    (unsigned long long)ps->counters_zero,
                    (unsigned long long)ps->counters_distinct.count,
                    (unsigned long long)ps->flags_zero,
                    (unsigned long long)ps->flags_distinct.count);
        }
    }
    if (st->pos_over_max > 0) {
        fprintf(out, " over_63=%llu", (unsigned long long)st->pos_over_max);
    }
    fprintf(out, "\n");

    /* 8. cross-tab of array length vs object type */
    if (st->crosstab.count > 1) {
        qsort(st->crosstab.entries, st->crosstab.count,
              sizeof(arc_scrlink_crosstab_entry), cmp_crosstab_entry);
    }
    fprintf(out, "probe scrlink: cross_tab array_length vs object_type (len,type=count):");
    for (size_t i = 0; i < st->crosstab.count; i++) {
        uint32_t len = st->crosstab.entries[i].len;
        uint32_t typ = st->crosstab.entries[i].object_type;
        uint64_t cnt = st->crosstab.entries[i].count;
        if (len <= 128) {
            fprintf(out, " (%u,%u)=%llu", len, typ, (unsigned long long)cnt);
        } else {
            fprintf(out, " ([%u..%u],%u)=%llu", len, len + 63, typ, (unsigned long long)cnt);
        }
    }
    fprintf(out, "\n");
}
