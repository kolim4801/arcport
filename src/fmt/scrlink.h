/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ScriptArray attachment probe tooling for script-vm.md §14 checks 7 and 8
 * (B-089, D-091).
 *
 * Walks resolved PRO, MOB, and SEC-embedded objects via existing VFS/readers,
 * reads each object's ScriptArray property (12-byte GameObjectScript elements,
 * fmt-pro.md, fmt-mob-sec.md §ObjectScript, script-vm.md §7.2), and aggregates:
 *   - objects scanned per container kind (PRO, MOB, SEC, total)
 *   - objects whose body decode stopped before ScriptArray bit (bit 31)
 *   - objects with ScriptArray present (presence flag != 0)
 *   - histogram of array length (bucketed for large ranges)
 *   - per-attachment-point-index presence of nonzero script_id (SAP 0..35)
 *   - count of script_id values with no matching .scr in the resolved set
 *   - distinct-value and zero counts of counters and flags per element position
 *   - cross-tab of array length vs object type
 *
 * Emits aggregates only: never filenames, paths, raw values or text. */
#ifndef ARCPORT_FMT_SCRLINK_H
#define ARCPORT_FMT_SCRLINK_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "fmt/object.h"

#define ARC_SCRLINK_MAX_SAP          36
#define ARC_SCRLINK_MAX_POS          64
#define ARC_SCRLINK_MAX_OBJECT_TYPES 18

typedef enum {
    ARC_SCRLINK_CONTAINER_PRO = 0,
    ARC_SCRLINK_CONTAINER_MOB = 1,
    ARC_SCRLINK_CONTAINER_SEC = 2,
    ARC_SCRLINK_CONTAINER_COUNT = 3
} arc_scrlink_container;

/* Distinct 32-bit integer set (for distinct counters/flags and distinct unresolved script IDs). */
typedef struct {
    uint32_t *items;
    size_t count;
    size_t cap;
} arc_scrlink_u32_set;

/* Statistics per element position (0..MAX_POS-1). */
typedef struct {
    uint64_t elem_count;
    uint64_t counters_zero;
    uint64_t counters_nonzero;
    uint64_t flags_zero;
    uint64_t flags_nonzero;
    arc_scrlink_u32_set counters_distinct;
    arc_scrlink_u32_set flags_distinct;
} arc_scrlink_pos_stat;

/* Dynamic histogram bucket. */
typedef struct {
    uint32_t val;
    uint64_t count;
} arc_scrlink_hist_entry;

typedef struct {
    arc_scrlink_hist_entry *entries;
    size_t count;
    size_t cap;
} arc_scrlink_hist;

/* Cross-tab entry: (array_length, object_type) -> count. */
typedef struct {
    uint32_t len;
    uint32_t object_type;
    uint64_t count;
} arc_scrlink_crosstab_entry;

typedef struct {
    arc_scrlink_crosstab_entry *entries;
    size_t count;
    size_t cap;
} arc_scrlink_crosstab;

/* Sorted set of resolved script numbers. */
typedef struct {
    int32_t *ids;
    size_t count;
    size_t cap;
    int is_sorted;
} arc_scrlink_scr_set;

/* Main probe aggregation state. */
typedef struct {
    /* Container scanned counts */
    uint64_t scanned[ARC_SCRLINK_CONTAINER_COUNT];
    uint64_t scanned_total;

    /* Objects whose body decode stopped before ScriptArray bit (bit 31) */
    uint64_t stopped_before_script_array[ARC_SCRLINK_CONTAINER_COUNT];
    uint64_t stopped_before_script_array_total;

    /* Objects with ScriptArray present */
    uint64_t script_array_present;
    uint64_t script_array_present_by_container[ARC_SCRLINK_CONTAINER_COUNT];
    uint64_t script_array_absent;
    uint64_t script_array_malformed;

    /* Histogram of array length */
    arc_scrlink_hist array_len_hist;

    /* Per-attachment-point-index presence of nonzero script_id */
    uint64_t sap_nonzero_script[ARC_SCRLINK_MAX_SAP];
    uint64_t sap_nonzero_script_over_35;

    /* Resolved .scr set and missing script_id tracking */
    arc_scrlink_scr_set resolved_scripts;
    uint64_t script_refs_checked;
    uint64_t unresolved_script_refs;
    arc_scrlink_u32_set unresolved_script_ids;

    /* Per element position statistics (§14 check 8) */
    arc_scrlink_pos_stat pos_stats[ARC_SCRLINK_MAX_POS];
    uint64_t pos_over_max;

    /* Cross-tab of array length vs object type */
    arc_scrlink_crosstab crosstab;
} arc_scrlink_state;

/* Lifecycle */
void arc_scrlink_init(arc_scrlink_state *st);
void arc_scrlink_free(arc_scrlink_state *st);

/* Add a resolved script number to the set */
int  arc_scrlink_add_resolved_script(arc_scrlink_state *st, int32_t script_id);
void arc_scrlink_sort_resolved_scripts(arc_scrlink_state *st);
int  arc_scrlink_has_resolved_script(const arc_scrlink_state *st, int32_t script_id);

/* Parse script number from a VFS .scr path (e.g. scr\01000 - name.scr -> 1000). */
int arc_scrlink_parse_scr_id(const char *path, int32_t *out_id);

/* Feed one object into the aggregation */
void arc_scrlink_add_object(arc_scrlink_state *st,
                            arc_scrlink_container container,
                            const arc_obj *obj,
                            const uint8_t *buf,
                            size_t buflen);

/* Print the aggregate report to stream (aggregate-only, never filenames/paths/raw values/text) */
void arc_scrlink_print(const arc_scrlink_state *st, FILE *out);

#endif /* ARCPORT_FMT_SCRLINK_H */
