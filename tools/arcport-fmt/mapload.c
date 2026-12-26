/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Map and object loading census (B-096, D-107).
 *
 * Validates the live map path (arc_map_loader + arc_proto_registry +
 * arc_map_source_vfs) end to end over every resolved map directory in the VFS:
 *
 *   - Enumerate all map directories via arc_vfs_enumerate in deterministic
 *     sorted order.
 *   - First map: arc_map_loader_open; subsequent maps: arc_map_loader_transition.
 *   - Record open outcomes per error code, map dimensions, and terrain readiness.
 *   - Walk each map in non-overlapping viewports of at most 256 sectors
 *     (16x16 sectors = 1024x1024 tiles) via arc_map_loader_view.
 *   - Tally sectors decoded / absent / failed per error code, decode_count,
 *     and miss_count.
 *   - For every SEC object of decoded sectors and every object of .mob files:
 *       1. Classify prototype reference (resolved_ok, unknown_bit_partial,
 *          missing_enoent, guid_or_packed, null_ref, is_prototype).
 *       2. For every valid bit (common 0..63 + per-type 64..159 from the shared
 *          wire table), call arc_map_resolve_object_field and tally INLINE /
 *          INHERITED / ABSENT / PROTO_MISSING / error-code by object type.
 *   - Record distinct proto numbers requested, registry hits/misses, transition
 *     baseline violations (resident sectors & cache bytes must return to baseline),
 *     and peak resident bytes.
 *   - Output strictly aggregate-only lines prefixed with "census mapload:".
 *     Zero paths, map names, proto numbers, field values, or text.
 *     Zero path separators ('/' or '\\') and zero file extensions in output. */

#include "mapload.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/mapkey.h"
#include "fmt/mob.h"
#include "fmt/object.h"
#include "fmt/pro.h"
#include "fmt/sec.h"
#include "map/maploader.h"
#include "map/mapsource.h"
#include "map/mapsource_vfs.h"
#include "map/proto.h"
#include "vfs/vfs.h"

/* Case-insensitive suffix check */
static int ends_with_ci(const char *str, const char *suffix)
{
    if (!str || !suffix) { return 0; }
    size_t slen = strlen(str);
    size_t xlen = strlen(suffix);
    if (slen < xlen) { return 0; }
    const char *p = str + slen - xlen;
    for (size_t i = 0; i < xlen; i++) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)suffix[i])) {
            return 0;
        }
    }
    return 1;
}

/* Case-insensitive string equality */
static int str_eq_ci(const char *a, const char *b)
{
    if (!a || !b) { return 0; }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) { return 0; }
        a++;
        b++;
    }
    return *a == *b;
}

/* Duplicate string helper */
static char *dup_str(const char *s)
{
    if (!s) { return NULL; }
    size_t len = strlen(s) + 1;
    char *copy = (char *)malloc(len);
    if (copy) { memcpy(copy, s, len); }
    return copy;
}

/* Parse numeric stem (base 10) into uint64_t */
static int is_numeric_stem(const char *stem, uint64_t *key_out)
{
    if (!stem || !*stem) { return 0; }
    for (const char *p = stem; *p; p++) {
        if (!isdigit((unsigned char)*p)) { return 0; }
    }
    char *end = NULL;
    errno = 0;
    unsigned long long val = strtoull(stem, &end, 10);
    if (errno != 0 || *end != '\0') { return 0; }
    if (key_out) { *key_out = (uint64_t)val; }
    return 1;
}

/* Hash set for tracking distinct requested prototype numbers */
typedef struct {
    int32_t *keys;
    uint8_t *occupied;
    size_t   cap;
    size_t   count;
} proto_set;

static int proto_set_init(proto_set *ps, size_t cap)
{
    ps->cap = cap < 64 ? 64 : cap;
    size_t p = 1;
    while (p < ps->cap) { p <<= 1; }
    ps->cap = p;
    ps->count = 0;
    ps->keys = (int32_t *)calloc(ps->cap, sizeof *ps->keys);
    ps->occupied = (uint8_t *)calloc(ps->cap, sizeof *ps->occupied);
    if (!ps->keys || !ps->occupied) {
        free(ps->keys);
        free(ps->occupied);
        ps->keys = NULL;
        ps->occupied = NULL;
        ps->cap = ps->count = 0;
        return -1;
    }
    return 0;
}

static void proto_set_free(proto_set *ps)
{
    free(ps->keys);
    free(ps->occupied);
    ps->keys = NULL;
    ps->occupied = NULL;
    ps->cap = ps->count = 0;
}

static int proto_set_add(proto_set *ps, int32_t num)
{
    if (!ps->keys) {
        if (proto_set_init(ps, 64) != 0) { return -1; }
    }
    if (ps->count * 2 >= ps->cap) {
        size_t old_cap = ps->cap;
        int32_t *old_keys = ps->keys;
        uint8_t *old_occ = ps->occupied;

        size_t new_cap = old_cap * 2;
        int32_t *new_keys = (int32_t *)calloc(new_cap, sizeof *new_keys);
        uint8_t *new_occ = (uint8_t *)calloc(new_cap, sizeof *new_occ);
        if (!new_keys || !new_occ) {
            free(new_keys);
            free(new_occ);
            return -1;
        }
        ps->keys = new_keys;
        ps->occupied = new_occ;
        ps->cap = new_cap;
        ps->count = 0;
        for (size_t i = 0; i < old_cap; i++) {
            if (old_occ[i]) {
                proto_set_add(ps, old_keys[i]);
            }
        }
        free(old_keys);
        free(old_occ);
    }
    uint64_t h = (uint64_t)(uint32_t)num * 0x9E3779B97F4A7C15ull;
    size_t idx = (size_t)(h >> 32) & (ps->cap - 1);
    while (ps->occupied[idx]) {
        if (ps->keys[idx] == num) { return 0; /* already present */ }
        idx = (idx + 1) & (ps->cap - 1);
    }
    ps->occupied[idx] = 1;
    ps->keys[idx] = num;
    ps->count++;
    return 1; /* newly added */
}

static void print_err_histogram(const char *name, const mapload_err_tally *et)
{
    printf("census mapload: %s total=%zu", name, mapload_total_errors(et));
    if (et->load_fail > 0) {
        printf(" load_fail=%zu", et->load_fail);
    }
    for (int i = 1; i <= 11; i++) {
        if (et->err[i] > 0) { printf(" err_-%d=%zu", i, et->err[i]); }
    }
    if (et->err_other > 0) { printf(" err_other=%zu", et->err_other); }
    printf("\n");
}

static int cmp_map_entries(const void *a, const void *b)
{
    const map_entry *ma = (const map_entry *)a;
    const map_entry *mb = (const map_entry *)b;
    return strcmp(ma->map_dir, mb->map_dir);
}

static int cmp_str_ptrs(const void *a, const void *b)
{
    const char * const *sa = (const char * const *)a;
    const char * const *sb = (const char * const *)b;
    return strcmp(*sa, *sb);
}

static int cb_collect_maps(const char *path, void *user)
{
    map_collector *mc = (map_collector *)user;
    if (!path) { return 0; }

    if (getenv("ARCPORT_TEST_ENUM_FAIL") || getenv("ARCPORT_TEST_ALLOC_FAIL")) {
        mc->failed = 1;
        return 1;
    }

    int in_maps = (strncmp(path, "maps\\", 5) == 0);

    if (!in_maps) {
        if (ends_with_ci(path, ".prp")) {
            mc->outside_prp++;
        } else if (ends_with_ci(path, ".sec")) {
            mc->outside_sec++;
        } else if (ends_with_ci(path, ".mob")) {
            mc->outside_mob++;
        }
        return 0;
    }

    const char *slash = strchr(path + 5, '\\');
    if (!slash) {
        /* File directly under maps\ */
        if (ends_with_ci(path, ".prp")) {
            mc->stray_maps_prp++;
        } else if (ends_with_ci(path, ".sec")) {
            mc->stray_maps_sec++;
        } else if (ends_with_ci(path, ".mob")) {
            mc->stray_maps_mob++;
        }
        return 0;
    }

    size_t dlen = (size_t)(slash - path);
    char dir_buf[512];
    if (dlen >= sizeof dir_buf) {
        mc->failed = 1;
        return 1;
    }
    memcpy(dir_buf, path, dlen);
    dir_buf[dlen] = '\0';

    /* Find or create map_entry */
    map_entry *cur = NULL;
    if (mc->count > 0 && strcmp(mc->maps[mc->count - 1].map_dir, dir_buf) == 0) {
        cur = &mc->maps[mc->count - 1];
    } else {
        for (size_t i = 0; i < mc->count; i++) {
            if (strcmp(mc->maps[i].map_dir, dir_buf) == 0) {
                cur = &mc->maps[i];
                break;
            }
        }
    }

    if (!cur) {
        if (mc->count == mc->cap) {
            size_t ncap = mc->cap ? mc->cap * 2 : 32;
            map_entry *nm = (map_entry *)realloc(mc->maps, ncap * sizeof *nm);
            if (!nm) {
                mc->failed = 1;
                return 1;
            }
            mc->maps = nm;
            mc->cap = ncap;
        }
        cur = &mc->maps[mc->count++];
        memset(cur, 0, sizeof *cur);
        cur->map_dir = dup_str(dir_buf);
        if (!cur->map_dir) {
            mc->failed = 1;
            return 1;
        }
    }

    if (ends_with_ci(path, ".prp")) {
        if (cur->prp_count == cur->prp_cap) {
            size_t ncap = cur->prp_cap ? cur->prp_cap * 2 : 8;
            char **np = (char **)realloc(cur->prp_paths, ncap * sizeof *np);
            if (!np) { mc->failed = 1; return 1; }
            cur->prp_paths = np;
            cur->prp_cap = ncap;
        }
        char *p = dup_str(path);
        if (!p) { mc->failed = 1; return 1; }
        cur->prp_paths[cur->prp_count++] = p;
    } else if (ends_with_ci(path, ".sec")) {
        if (cur->sec_count == cur->sec_cap) {
            size_t ncap = cur->sec_cap ? cur->sec_cap * 2 : 16;
            char **np = (char **)realloc(cur->sec_paths, ncap * sizeof *np);
            if (!np) { mc->failed = 1; return 1; }
            cur->sec_paths = np;
            cur->sec_cap = ncap;
        }
        char *p = dup_str(path);
        if (!p) { mc->failed = 1; return 1; }
        cur->sec_paths[cur->sec_count++] = p;
    } else if (ends_with_ci(path, ".mob")) {
        if (cur->mob_count == cur->mob_cap) {
            size_t ncap = cur->mob_cap ? cur->mob_cap * 2 : 16;
            char **np = (char **)realloc(cur->mob_paths, ncap * sizeof *np);
            if (!np) { mc->failed = 1; return 1; }
            cur->mob_paths = np;
            cur->mob_cap = ncap;
        }
        char *mp = dup_str(path);
        if (!mp) { mc->failed = 1; return 1; }
        cur->mob_paths[cur->mob_count++] = mp;
    }

    return 0;
}

void mapload_collector_free(map_collector *mc)
{
    if (!mc) { return; }
    for (size_t i = 0; i < mc->count; i++) {
        free(mc->maps[i].map_dir);
        for (size_t j = 0; j < mc->maps[i].prp_count; j++) {
            free(mc->maps[i].prp_paths[j]);
        }
        free(mc->maps[i].prp_paths);
        for (size_t j = 0; j < mc->maps[i].sec_count; j++) {
            free(mc->maps[i].sec_paths[j]);
        }
        free(mc->maps[i].sec_paths);
        for (size_t j = 0; j < mc->maps[i].mob_count; j++) {
            free(mc->maps[i].mob_paths[j]);
        }
        free(mc->maps[i].mob_paths);
    }
    free(mc->maps);
    mc->maps = NULL;
    mc->count = mc->cap = 0;
}

int mapload_collect_maps(arc_vfs *v, map_collector *out)
{
    if (!v || !out) { return -1; }
    memset(out, 0, sizeof *out);
    if (arc_vfs_enumerate(v, NULL, cb_collect_maps, out) != 0 || out->failed) {
        mapload_collector_free(out);
        return -1;
    }

    if (out->count > 1) {
        qsort(out->maps, out->count, sizeof(map_entry), cmp_map_entries);
    }
    for (size_t i = 0; i < out->count; i++) {
        if (out->maps[i].mob_count > 1) {
            qsort(out->maps[i].mob_paths, out->maps[i].mob_count, sizeof(char *), cmp_str_ptrs);
        }
    }
    return 0;
}

/* Object and field census state */
typedef struct {
    size_t sec_objects;
    size_t mob_objects;

    /* (1) Header invalid */
    mapload_err_tally header_invalid;

    /* Prototype reference classification (6 categories) */
    size_t proto_ref_resolved_ok;
    size_t proto_ref_unknown_bit_partial;
    size_t proto_ref_missing_enoent;
    size_t proto_ref_guid_or_packed;
    size_t proto_ref_null_ref;
    size_t proto_ref_is_prototype;

    /* (2) proto_ref_error counter histogrammed by error code */
    mapload_err_tally proto_ref_error;

    /* Prototype registry requests */
    size_t proto_requests_total;
    size_t lookups_ok;
    size_t lookups_failed;
    proto_set proto_req_set;
    int alloc_failed;
    int hard_fail;

    /* Field resolution tallies by objectType (0..17) */
    size_t fields_inline_by_type[18];
    size_t fields_inherited_by_type[18];
    size_t fields_absent_by_type[18];
    size_t fields_proto_missing_by_type[18];
    size_t fields_error_by_type[18];

    size_t fields_inline_total;
    size_t fields_inherited_total;
    size_t fields_absent_total;
    size_t fields_proto_missing_total;
    size_t fields_error_total;
    size_t fields_total;

    mapload_err_tally field_errs;
} object_census_state;

static void census_process_object(arc_map_loader *loader, const arc_obj *obj,
                                  const uint8_t *base, size_t base_len,
                                  int is_mob, object_census_state *st)
{
    if (is_mob) {
        st->mob_objects++;
    } else {
        st->sec_objects++;
    }

    /* (1) Header validity: parse must have gotten through header AND bitmap
     * (obj->bitmap_valid + object_type < 18 / arc_obj_bitmap_len != 0).
     * Header-invalid objects are tallied once in header_invalid (by outcome/error code)
     * and skip proto-ref classification and field resolution entirely. */
    int header_valid = obj->type_valid && obj->bitmap_valid &&
                       (obj->object_type < 18) &&
                       (arc_obj_bitmap_len(obj->object_type) != 0) &&
                       (obj->outcome != ARC_PRO_BAD_HEADER);
    if (!header_valid) {
        int err = arc_obj_outcome_code(obj->outcome);
        if (err == ARC_FMT_OK) { err = ARC_FMT_EMAGIC; }
        mapload_tally_err(&st->header_invalid, err);
        return;
    }

    /* 1. Classify prototype reference */
    if (obj->is_prototype) {
        st->proto_ref_is_prototype++;
    } else if (obj->proto_id.oid_type == 0) {
        st->proto_ref_null_ref++;
    } else {
        int32_t proto_num = 0;
        if (arc_pro_objectid_proto_number(&obj->proto_id, &proto_num)) {
            if (proto_set_add(&st->proto_req_set, proto_num) < 0) {
                st->alloc_failed = 1;
                st->hard_fail = 1;
            }
            st->proto_requests_total++;

            const arc_pro *p = NULL;
            int prc = arc_proto_registry_get(arc_map_loader_protos(loader), proto_num, &p);
            if (prc == ARC_FMT_OK && p != NULL) {
                st->lookups_ok++;
                if (arc_pro_result(p) == ARC_PRO_UNKNOWN_BIT) {
                    st->proto_ref_unknown_bit_partial++;
                } else {
                    st->proto_ref_resolved_ok++;
                }
            } else {
                if (prc == ARC_FMT_ENOMEM || prc == ARC_FMT_EIO) {
                    st->hard_fail = 1;
                }
                st->lookups_failed++;
                if (prc == ARC_FMT_ENOENT) {
                    st->proto_ref_missing_enoent++;
                } else {
                    mapload_tally_err(&st->proto_ref_error, prc);
                }
            }
        } else {
            st->proto_ref_guid_or_packed++;
        }
    }

    /* 2. Resolve every valid field bit */
    uint32_t t = obj->object_type;
    if (t < 18) {
        for (uint32_t bit = 0; bit < 160; bit++) {
            if (arc_pro_default_wire(t, bit, NULL) != ARC_PRO_WT_UNKNOWN) {
                arc_resolved_field rf;
                int rrc = arc_map_resolve_object_field(loader, obj, base, base_len, bit, &rf);
                st->fields_total++;
                if (rrc == ARC_FMT_OK) {
                    switch (rf.source) {
                    case ARC_FIELD_INLINE:
                        st->fields_inline_by_type[t]++;
                        st->fields_inline_total++;
                        break;
                    case ARC_FIELD_INHERITED:
                        st->fields_inherited_by_type[t]++;
                        st->fields_inherited_total++;
                        break;
                    case ARC_FIELD_ABSENT:
                        st->fields_absent_by_type[t]++;
                        st->fields_absent_total++;
                        break;
                    case ARC_FIELD_PROTO_MISSING:
                        st->fields_proto_missing_by_type[t]++;
                        st->fields_proto_missing_total++;
                        break;
                    }
                } else if (rrc == ARC_FMT_ENOENT || rf.source == ARC_FIELD_PROTO_MISSING) {
                    st->fields_proto_missing_by_type[t]++;
                    st->fields_proto_missing_total++;
                } else {
                    if (rrc == ARC_FMT_ENOMEM || rrc == ARC_FMT_EIO) {
                        st->hard_fail = 1;
                    }
                    st->fields_error_by_type[t]++;
                    st->fields_error_total++;
                    mapload_tally_err(&st->field_errs, rrc);
                }
            }
        }
    }
}

/* Hook for sector load failure injection */
static int (*s_real_src_read)(void *ctx, const char *path, void **data_out, size_t *size_out) = NULL;
static int s_inject_sec_fail = 0;

/* B-117: basename-targeted read-failure injection. chmod 0000 does not block
 * reads for root, so the census unreadable-file regressions need an injection
 * path on hosts where the test runs as root. Fails exactly the reads whose
 * final path component matches; returns -1 like vfs_read_cb on an unreadable
 * loose file (the loader/proto registry map that to ARC_FMT_EIO). */
static const char *s_inject_read_fail_name = NULL;

static int injected_src_read(void *ctx, const char *path, void **data_out, size_t *size_out)
{
    if (s_inject_sec_fail && path && ends_with_ci(path, ".sec")) {
        s_inject_sec_fail = 0;
        return ARC_FMT_ENOENT;
    }
    if (s_inject_read_fail_name && path) {
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        const char *bs = strrchr(base, '\\');   /* VFS keys use backslashes */
        if (bs) { base = bs + 1; }
        if (strcmp(base, s_inject_read_fail_name) == 0) {
            return -1;
        }
    }
    return s_real_src_read(ctx, path, data_out, size_out);
}

int census_mapload(arc_vfs *v)
{
    if (!v) { return 1; }

    /* Enumerate all map directories and .prp/.sec/.mob files */
    map_collector collector;
    if (mapload_collect_maps(v, &collector) != 0) {
        fprintf(stderr, "census mapload: enumeration failed\n");
        return 1;
    }

    arc_map_source ms = arc_map_source_vfs(v);
    if (!ms.read) {
        fprintf(stderr, "census mapload: failed to create map source\n");
        mapload_collector_free(&collector);
        return 1;
    }

    s_inject_read_fail_name = getenv("ARCPORT_TEST_READ_FAIL_NAME");
    if (getenv("ARCPORT_TEST_SECTOR_LOAD_FAIL")) {
        s_real_src_read = ms.read;
        s_inject_sec_fail = 1;
        ms.read = injected_src_read;
    } else if (s_inject_read_fail_name) {
        s_real_src_read = ms.read;
        ms.read = injected_src_read;
    }

    arc_map_loader *loader = arc_map_loader_new(ms, 0);
    if (!loader) {
        fprintf(stderr, "census mapload: failed to create map loader\n");
        arc_map_source_vfs_free(&ms);
        mapload_collector_free(&collector);
        return 1;
    }

    /* Census metrics */
    size_t open_ok = 0;
    size_t open_fail = 0;
    mapload_err_tally open_errs;
    memset(&open_errs, 0, sizeof open_errs);

    size_t dims_set = 0;
    size_t dims_zero = 0;
    size_t dims_equal = 0;
    size_t dims_differ = 0;
    uint64_t min_w = 0, max_w = 0, min_h = 0, max_h = 0;

    size_t terrain_ready = 0;
    size_t terrain_not_ready = 0;

    size_t sectors_total = 0;
    size_t sectors_decoded = 0;
    size_t sectors_absent = 0;
    size_t sectors_failed = 0;
    mapload_err_tally sector_errs;
    memset(&sector_errs, 0, sizeof sector_errs);

    size_t total_transitions = 0;
    size_t baseline_violations = 0;
    size_t peak_resident_bytes = 0;

    int baseline_established = 0;
    size_t baseline_sectors = 0;
    size_t baseline_bytes = 0;

    /* .mob read / parse failures */
    mapload_err_tally mob_read_fail;
    memset(&mob_read_fail, 0, sizeof mob_read_fail);
    mapload_err_tally mob_parse_fail;
    memset(&mob_parse_fail, 0, sizeof mob_parse_fail);

    /* (3) Hard fail flag set by ENOMEM or VFS read failure on an existing key */
    int hard_fail = 0;

    /* (2) Coverage counters for resolved keys: visited, unvisited_in_maps, outside */
    size_t visited_prp = 0;
    size_t visited_sec = 0;
    size_t visited_mob = 0;
    size_t unvisited_in_maps_prp = collector.stray_maps_prp;
    size_t unvisited_in_maps_sec = collector.stray_maps_sec;
    size_t unvisited_in_maps_mob = collector.stray_maps_mob;

    object_census_state obj_st;
    memset(&obj_st, 0, sizeof obj_st);
    if (proto_set_init(&obj_st.proto_req_set, 256) != 0) {
        fprintf(stderr, "census mapload: proto_set allocation failed\n");
        arc_map_loader_free(loader);
        arc_map_source_vfs_free(&ms);
        mapload_collector_free(&collector);
        return 1;
    }

    for (size_t mi = 0; mi < collector.count; mi++) {
        map_entry *cur_map = &collector.maps[mi];
        const char *map_dir = cur_map->map_dir;

        /* Baseline: establish from first map that opens OK (not only map 0) */
        int rc = (!baseline_established) ? arc_map_loader_open(loader, map_dir)
                                         : arc_map_loader_transition(loader, map_dir);

        mapload_tally_err(&open_errs, rc);
        if (rc == ARC_FMT_ENOMEM || rc == ARC_FMT_EIO) {
            hard_fail = 1;
        }

        if (rc == ARC_FMT_OK) {
            open_ok++;
        } else {
            open_fail++;
            /* Failed map open: all .prp, .sec, .mob in this directory are unvisited_in_maps */
            unvisited_in_maps_prp += cur_map->prp_count;
            unvisited_in_maps_sec += cur_map->sec_count;
            unvisited_in_maps_mob += cur_map->mob_count;
            continue;
        }

        if (!baseline_established) {
            baseline_sectors = arc_map_loader_resident_sectors(loader);
            arc_cache_stats bs;
            arc_map_loader_cache_stats(loader, &bs);
            baseline_bytes = bs.by_tag[ARC_CACHE_TAG_SECTOR].bytes;
            baseline_established = 1;
        } else {
            total_transitions++;
            size_t cur_sec = arc_map_loader_resident_sectors(loader);
            arc_cache_stats cur_cs;
            arc_map_loader_cache_stats(loader, &cur_cs);
            size_t cur_bytes = cur_cs.by_tag[ARC_CACHE_TAG_SECTOR].bytes;
            if (cur_sec != baseline_sectors || cur_bytes != baseline_bytes) {
                baseline_violations++;
            }
        }

        /* Track peak resident bytes */
        arc_cache_stats cstat;
        arc_map_loader_cache_stats(loader, &cstat);
        if (cstat.by_tag[ARC_CACHE_TAG_SECTOR].bytes > peak_resident_bytes) {
            peak_resident_bytes = cstat.by_tag[ARC_CACHE_TAG_SECTOR].bytes;
        }

        /* Map dimensions and terrain readiness */
        uint64_t w = arc_map_loader_width(loader);
        uint64_t h = arc_map_loader_height(loader);

        /* Coverage: .prp accounting in opened map (counts only map.prp files actually read) */
        size_t dirlen = strlen(map_dir);
        for (size_t pi = 0; pi < cur_map->prp_count; pi++) {
            const char *pp = cur_map->prp_paths[pi];
            const char *rel = pp + dirlen;
            if (*rel == '\\') { rel++; }
            if (str_eq_ci(rel, "map.prp") && (w > 0 && h > 0)) {
                visited_prp++;
            } else {
                unvisited_in_maps_prp++;
            }
        }

        if (w > 0 && h > 0) {
            dims_set++;
            if (w == h) { dims_equal++; } else { dims_differ++; }
            if (dims_set == 1 || w < min_w) { min_w = w; }
            if (dims_set == 1 || w > max_w) { max_w = w; }
            if (dims_set == 1 || h < min_h) { min_h = h; }
            if (dims_set == 1 || h > max_h) { max_h = h; }

            uint32_t max_sx = arc_tile_to_sector((uint32_t)(w - 1));
            uint32_t max_sy = arc_tile_to_sector((uint32_t)(h - 1));

            /* Coverage: .sec accounting in opened map with valid dimensions */
            for (size_t si = 0; si < cur_map->sec_count; si++) {
                const char *sp = cur_map->sec_paths[si];
                const char *rel = sp + dirlen;
                if (*rel == '\\') { rel++; }
                if (strchr(rel, '\\') != NULL) {
                    unvisited_in_maps_sec++;
                    continue;
                }
                size_t rlen = strlen(rel);
                if (rlen < 5 || rlen - 4 >= 64) {
                    unvisited_in_maps_sec++;
                    continue;
                }
                char stem[64];
                memcpy(stem, rel, rlen - 4);
                stem[rlen - 4] = '\0';
                uint64_t key = 0;
                if (!is_numeric_stem(stem, &key)) {
                    unvisited_in_maps_sec++;
                    continue;
                }
                char canon[64];
                snprintf(canon, sizeof canon, "%llu", (unsigned long long)key);
                if (strcmp(stem, canon) != 0) {
                    unvisited_in_maps_sec++;
                    continue;
                }
                uint32_t sx = 0, sy = 0;
                arc_sector_key_unpack(key, &sx, &sy);
                if (arc_sector_key(sx, sy) != key) {
                    unvisited_in_maps_sec++;
                    continue;
                }
                if (sx > max_sx || sy > max_sy) {
                    unvisited_in_maps_sec++;
                } else {
                    visited_sec++;
                }
            }
        } else {
            dims_zero++;
            /* Missing or zero dims: all .sec in this map are unvisited_in_maps */
            unvisited_in_maps_sec += cur_map->sec_count;
        }

        int tr = arc_map_terrain_ready(loader);
        if (tr) { terrain_ready++; } else { terrain_not_ready++; }

        /* Viewport loop: iterate with 64-bit coordinates, clamp each viewport end
         * to map edge without signed overflow, keep at most 256 sectors per view */
        if (w > 0 && h > 0) {
            for (uint64_t y = 0; y < h; y += 1024) {
                uint64_t vh = (y + 1024 <= h) ? 1024 : (h - y);
                for (uint64_t x = 0; x < w; x += 1024) {
                    uint64_t vw = (x + 1024 <= w) ? 1024 : (w - x);

                    arc_map_loader_view(loader, (int)x, (int)y, (int)vw, (int)vh);

                    arc_cache_stats vs;
                    arc_map_loader_cache_stats(loader, &vs);
                    if (vs.by_tag[ARC_CACHE_TAG_SECTOR].bytes > peak_resident_bytes) {
                        peak_resident_bytes = vs.by_tag[ARC_CACHE_TAG_SECTOR].bytes;
                    }

                    uint64_t tx0 = x;
                    uint64_t ty0 = y;
                    uint64_t tx1 = x + vw - 1;
                    uint64_t ty1 = y + vh - 1;

                    uint32_t sx0 = arc_tile_to_sector((uint32_t)tx0);
                    uint32_t sx1 = arc_tile_to_sector((uint32_t)tx1);
                    uint32_t sy0 = arc_tile_to_sector((uint32_t)ty0);
                    uint32_t sy1 = arc_tile_to_sector((uint32_t)ty1);

                    for (uint32_t sy = sy0; sy <= sy1; sy++) {
                        for (uint32_t sx = sx0; sx <= sx1; sx++) {
                            sectors_total++;
                            char sec_path[600];
                            arc_map_sector_path(map_dir, sx, sy, sec_path, sizeof sec_path);
                            const arc_sec *sec = arc_map_loader_sector_sec(loader, sx, sy);
                            if (sec != NULL) {
                                sectors_decoded++;
                                size_t n_objs = arc_sec_object_count(sec);
                                size_t sec_len = 0;
                                const uint8_t *sec_base = arc_sec_bytes(sec, &sec_len);
                                for (size_t oi = 0; oi < n_objs; oi++) {
                                    arc_obj obj;
                                    arc_sec_object_at(sec, oi, &obj);
                                    census_process_object(loader, &obj, sec_base, sec_len, 0, &obj_st);
                                }
                            } else {
                                if (!arc_vfs_exists(v, sec_path)) {
                                    sectors_absent++;
                                } else {
                                    size_t rawlen = 0;
                                    void *raw = arc_vfs_read(v, sec_path, &rawlen, NULL, 0);
                                    if (!raw) {
                                        sectors_failed++;
                                        hard_fail = 1;
                                        mapload_tally_sector_failure(&sector_errs, ARC_FMT_ENOENT);
                                    } else {
                                        arc_sec *failed_sec = NULL;
                                        int prc = arc_sec_parse((const uint8_t *)raw, rawlen, NULL, NULL, &failed_sec);
                                        free(raw);
                                        if (failed_sec) { arc_sec_free(failed_sec); }
                                        sectors_failed++;
                                        if (prc == ARC_FMT_ENOMEM) {
                                            hard_fail = 1;
                                        }
                                        mapload_tally_sector_failure(&sector_errs, prc);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        /* Process .mob files in this map directory */
        for (size_t mi_mob = 0; mi_mob < cur_map->mob_count; mi_mob++) {
            visited_mob++;
            const char *mob_path = cur_map->mob_paths[mi_mob];
            void *raw = NULL;
            size_t rawlen = 0;
            int rrc = ms.read(ms.ctx, mob_path, &raw, &rawlen);
            if (rrc != 0 || !raw) {
                int rcode = (rrc < 0) ? rrc : ARC_FMT_ENOENT;
                mapload_tally_err(&mob_read_fail, rcode);
                hard_fail = 1;
                continue;
            }

            arc_mob *mob = NULL;
            int prc = arc_mob_parse((const uint8_t *)raw, rawlen, NULL, NULL, &mob);
            free(raw);
            if (prc != ARC_FMT_OK) {
                mapload_tally_err(&mob_parse_fail, prc);
                if (prc == ARC_FMT_ENOMEM) {
                    hard_fail = 1;
                }
            }
            if (mob) {
                const arc_obj *o = arc_mob_object(mob);
                size_t mob_len = 0;
                const uint8_t *mob_base = arc_mob_bytes(mob, &mob_len);
                census_process_object(loader, o, mob_base, mob_len, 1, &obj_st);
                arc_mob_free(mob);
            } else if (prc == ARC_FMT_OK) {
                mapload_tally_err(&mob_parse_fail, ARC_FMT_ENOMEM);
                hard_fail = 1;
            }
        }
    }

    /* Print aggregate-only census lines (strict format: no paths, no separators, no extensions) */
    printf("census mapload: maps total=%zu open_ok=%zu open_fail=%zu\n",
           collector.count, open_ok, open_fail);

    printf("census mapload: open_outcome ok=%zu total_errors=%zu",
           open_errs.ok, mapload_total_errors(&open_errs));
    for (int i = 1; i <= 11; i++) {
        if (open_errs.err[i] > 0) { printf(" err_-%d=%zu", i, open_errs.err[i]); }
    }
    if (open_errs.err_other > 0) { printf(" err_other=%zu", open_errs.err_other); }
    printf("\n");

    printf("census mapload: dims set=%zu zero=%zu equal=%zu differ=%zu min_w=%" PRIu64 " max_w=%" PRIu64 " min_h=%" PRIu64 " max_h=%" PRIu64 "\n",
           dims_set, dims_zero, dims_equal, dims_differ, min_w, max_w, min_h, max_h);

    printf("census mapload: terrain ready=%zu not_ready=%zu\n",
           terrain_ready, terrain_not_ready);

    printf("census mapload: sectors total=%zu decoded=%zu absent=%zu failed=%zu decode_count=%" PRIu64 " miss_count=%" PRIu64 "\n",
           sectors_total, sectors_decoded, sectors_absent, sectors_failed,
           (uint64_t)arc_map_loader_decode_count(loader),
           (uint64_t)arc_map_loader_miss_count(loader));

    print_err_histogram("sector_failures", &sector_errs);

    printf("census mapload: objects sec=%zu mob=%zu total=%zu\n",
           obj_st.sec_objects, obj_st.mob_objects, obj_st.sec_objects + obj_st.mob_objects);

    print_err_histogram("header_invalid", &obj_st.header_invalid);

    print_err_histogram("mob_read_fail", &mob_read_fail);
    print_err_histogram("mob_parse_fail", &mob_parse_fail);

    printf("census mapload: proto_ref resolved_ok=%zu unknown_bit_partial=%zu missing_enoent=%zu guid_or_packed=%zu null_ref=%zu is_prototype=%zu\n",
           obj_st.proto_ref_resolved_ok, obj_st.proto_ref_unknown_bit_partial,
           obj_st.proto_ref_missing_enoent, obj_st.proto_ref_guid_or_packed,
           obj_st.proto_ref_null_ref, obj_st.proto_ref_is_prototype);

    print_err_histogram("proto_ref_error", &obj_st.proto_ref_error);

    arc_proto_stats pstats;
    arc_proto_registry_stats(arc_map_loader_protos(loader), &pstats);

    printf("census mapload: proto_requests total=%zu distinct=%zu lookups_ok=%zu lookups_failed=%zu cache_hits=%zu cache_misses=%zu loaded=%zu cached_misses=%zu\n",
           obj_st.proto_requests_total, obj_st.proto_req_set.count,
           obj_st.lookups_ok, obj_st.lookups_failed,
           pstats.cache_hits, pstats.cache_misses,
           pstats.loaded, pstats.cached_misses);

    printf("census mapload: transitions total=%zu baseline_violations=%zu peak_resident_bytes=%zu\n",
           total_transitions, baseline_violations, peak_resident_bytes);

    printf("census mapload: fields total=%zu inline=%zu inherited=%zu absent=%zu proto_missing=%zu errors=%zu\n",
           obj_st.fields_total, obj_st.fields_inline_total, obj_st.fields_inherited_total,
           obj_st.fields_absent_total, obj_st.fields_proto_missing_total,
           obj_st.fields_error_total);

    print_err_histogram("field_errors", &obj_st.field_errs);

    for (uint32_t t = 0; t < 18; t++) {
        printf("census mapload: fields_by_type type=%u inline=%zu inherited=%zu absent=%zu proto_missing=%zu errors=%zu\n",
               t, obj_st.fields_inline_by_type[t], obj_st.fields_inherited_by_type[t],
               obj_st.fields_absent_by_type[t], obj_st.fields_proto_missing_by_type[t],
               obj_st.fields_error_by_type[t]);
    }

    size_t total_prp = visited_prp + unvisited_in_maps_prp + collector.outside_prp;
    size_t total_sec = visited_sec + unvisited_in_maps_sec + collector.outside_sec;
    size_t total_mob = visited_mob + unvisited_in_maps_mob + collector.outside_mob;

    printf("census mapload: coverage visited_prp=%zu visited_sec=%zu visited_mob=%zu unvisited_in_maps_prp=%zu unvisited_in_maps_sec=%zu unvisited_in_maps_mob=%zu outside_prp=%zu outside_sec=%zu outside_mob=%zu total_prp=%zu total_sec=%zu total_mob=%zu\n",
           visited_prp, visited_sec, visited_mob,
           unvisited_in_maps_prp, unvisited_in_maps_sec, unvisited_in_maps_mob,
           collector.outside_prp, collector.outside_sec, collector.outside_mob,
           total_prp, total_sec, total_mob);

    /* Teardown */
    proto_set_free(&obj_st.proto_req_set);
    arc_map_loader_free(loader);
    arc_map_source_vfs_free(&ms);
    mapload_collector_free(&collector);

    if (hard_fail || obj_st.hard_fail || obj_st.alloc_failed) {
        fprintf(stderr, "census mapload: hard failure encountered\n");
        return 1;
    }
    return 0;
}
