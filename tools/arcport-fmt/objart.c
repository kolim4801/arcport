/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SEC+MOB object ArtID and art key census (B-100, D-115). See objart.h. */
#include "objart.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/objaid.h"
#include "fmt/art.h"
#include "fmt/fmt.h"
#include "fmt/mob.h"
#include "fmt/sec.h"
#include "map/maploader.h"
#include "map/mapsource_vfs.h"
#include "map/objfield.h"
#include "map/proto.h"
#include "mapload.h"

/* ---- String hash set for distinct canonical paths ------------------------ */

typedef struct {
    char    *path;
    uint32_t hash;
} path_entry;

typedef struct {
    path_entry *entries;
    size_t      cap;
    size_t      count;
} path_set;

static uint32_t hash_ci(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        if (c >= 'A' && c <= 'Z') { c = (unsigned char)(c + ('a' - 'A')); }
        h = (h ^ c) * 16777619u;
        s++;
    }
    return h;
}

static int strcasecmp_ci(const char *a, const char *b)
{
    if (!a || !b) { return (a == b) ? 0 : (a ? 1 : -1); }
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') { ca = (unsigned char)(ca + ('a' - 'A')); }
        if (cb >= 'A' && cb <= 'Z') { cb = (unsigned char)(cb + ('a' - 'A')); }
        if (ca != cb) { return (int)ca - (int)cb; }
        a++;
        b++;
    }
    unsigned char ca = (unsigned char)*a;
    unsigned char cb = (unsigned char)*b;
    if (ca >= 'A' && ca <= 'Z') { ca = (unsigned char)(ca + ('a' - 'A')); }
    if (cb >= 'A' && cb <= 'Z') { cb = (unsigned char)(cb + ('a' - 'A')); }
    return (int)ca - (int)cb;
}

static int path_set_init(path_set *ps, size_t cap)
{
    if (cap < 16) { cap = 16; }
    size_t p = 16;
    while (p < cap) { p <<= 1; }
    ps->cap = p;
    ps->count = 0;
    ps->entries = (path_entry *)calloc(ps->cap, sizeof(path_entry));
    return ps->entries ? 0 : -1;
}

static void path_set_free(path_set *ps)
{
    if (!ps || !ps->entries) { return; }
    for (size_t i = 0; i < ps->cap; i++) {
        if (ps->entries[i].path) {
            free(ps->entries[i].path);
        }
    }
    free(ps->entries);
    memset(ps, 0, sizeof *ps);
}

static int path_set_insert(path_set *ps, const char *path)
{
    if (!ps || !path) { return -1; }
    if (ps->count * 2 >= ps->cap) {
        size_t old_cap = ps->cap;
        path_entry *old_entries = ps->entries;
        size_t new_cap = old_cap * 2;
        path_entry *new_entries = (path_entry *)calloc(new_cap, sizeof(path_entry));
        if (!new_entries) { return -1; }

        ps->entries = new_entries;
        ps->cap = new_cap;
        ps->count = 0;

        size_t mask = new_cap - 1;
        for (size_t i = 0; i < old_cap; i++) {
            if (old_entries[i].path != NULL) {
                uint32_t h = old_entries[i].hash;
                size_t idx = h & mask;
                while (ps->entries[idx].path != NULL) {
                    idx = (idx + 1) & mask;
                }
                ps->entries[idx] = old_entries[i];
                ps->count++;
            }
        }
        free(old_entries);
    }

    uint32_t h = hash_ci(path);
    size_t mask = ps->cap - 1;
    size_t idx = h & mask;

    while (ps->entries[idx].path != NULL) {
        if (ps->entries[idx].hash == h && strcasecmp_ci(ps->entries[idx].path, path) == 0) {
            return 0; /* already present */
        }
        idx = (idx + 1) & mask;
    }

    size_t len = strlen(path) + 1;
    char *copy = (char *)malloc(len);
    if (!copy) { return -1; }
    memcpy(copy, path, len);

    ps->entries[idx].path = copy;
    ps->entries[idx].hash = h;
    ps->count++;
    return 1;
}

/* ---- Cached ART Header lookup table -------------------------------------- */

typedef struct {
    char    *path;
    uint32_t hash;
    int      parsed;
    int      parse_ok;
    int      open_rc;
    uint32_t flags;
    uint32_t frame_count;
    uint32_t rotations;
    int      static_lenient;
} art_cache_node;

typedef struct {
    art_cache_node *nodes;
    size_t          cap;
    size_t          count;
} art_cache;

static int art_cache_init(art_cache *ac, size_t cap)
{
    if (!ac) { return -1; }
    if (cap < 16) { cap = 16; }
    size_t p = 16;
    while (p < cap) { p <<= 1; }
    ac->cap = p;
    ac->count = 0;
    ac->nodes = (art_cache_node *)calloc(ac->cap, sizeof(art_cache_node));
    return ac->nodes ? 0 : -1;
}

static void art_cache_free(art_cache *ac)
{
    if (!ac || !ac->nodes) { return; }
    for (size_t i = 0; i < ac->cap; i++) {
        if (ac->nodes[i].path) {
            free(ac->nodes[i].path);
        }
    }
    free(ac->nodes);
    memset(ac, 0, sizeof *ac);
}

static int art_cache_lookup(art_cache *ac, arc_vfs *v, const char *path,
                            int *parse_ok_out, int *open_rc_out, uint32_t *flags_out,
                            uint32_t *frames_out, uint32_t *rots_out,
                            int *static_lenient_out)
{
    if (!ac || !path) { return -1; }
    if (ac->count * 2 >= ac->cap) {
        size_t old_cap = ac->cap;
        art_cache_node *old_nodes = ac->nodes;
        size_t new_cap = old_cap * 2;
        art_cache_node *new_nodes = (art_cache_node *)calloc(new_cap, sizeof(art_cache_node));
        if (!new_nodes) {
            return -1;
        }
        ac->nodes = new_nodes;
        ac->cap = new_cap;
        ac->count = 0;
        size_t mask = new_cap - 1;
        for (size_t i = 0; i < old_cap; i++) {
            if (old_nodes[i].path != NULL) {
                uint32_t h = old_nodes[i].hash;
                size_t idx = h & mask;
                while (ac->nodes[idx].path != NULL) {
                    idx = (idx + 1) & mask;
                }
                ac->nodes[idx] = old_nodes[i];
                ac->count++;
            }
        }
        free(old_nodes);
    }

    uint32_t h = hash_ci(path);
    size_t mask = ac->cap - 1;
    size_t idx = h & mask;

    while (ac->nodes[idx].path != NULL) {
        if (ac->nodes[idx].hash == h && strcasecmp_ci(ac->nodes[idx].path, path) == 0) {
            if (parse_ok_out) { *parse_ok_out = ac->nodes[idx].parse_ok; }
            if (open_rc_out)  { *open_rc_out  = ac->nodes[idx].open_rc; }
            if (flags_out)    { *flags_out    = ac->nodes[idx].flags; }
            if (frames_out)   { *frames_out   = ac->nodes[idx].frame_count; }
            if (rots_out)     { *rots_out     = ac->nodes[idx].rotations; }
            if (static_lenient_out) { *static_lenient_out = ac->nodes[idx].static_lenient; }
            return 1;
        }
        idx = (idx + 1) & mask;
    }

    /* Not in cache: inspect through VFS */
    size_t data_len = 0;
    void *data = arc_vfs_read(v, path, &data_len, NULL, 0);
    int parse_ok = 0;
    int open_rc = ARC_FMT_ENOENT;
    uint32_t flags = 0;
    uint32_t frame_count = 0;
    uint32_t rotations = 0;
    int static_lenient = 0;

    if (data) {
        arc_art a;
        open_rc = arc_art_open((const uint8_t *)data, data_len, &a);
        if (open_rc == ARC_FMT_OK) {
            parse_ok = 1;
            flags = a.hdr.flags;
            frame_count = a.hdr.frame_count;
            rotations = a.hdr.rotations;
            static_lenient = a.static_lenient;
        }
        free(data);
    }

    size_t len = strlen(path) + 1;
    char *copy = (char *)malloc(len);
    if (!copy) { return -1; }
    memcpy(copy, path, len);

    ac->nodes[idx].path = copy;
    ac->nodes[idx].hash = h;
    ac->nodes[idx].parsed = 1;
    ac->nodes[idx].parse_ok = parse_ok;
    ac->nodes[idx].open_rc = open_rc;
    ac->nodes[idx].flags = flags;
    ac->nodes[idx].frame_count = frame_count;
    ac->nodes[idx].rotations = rotations;
    ac->nodes[idx].static_lenient = static_lenient;
    ac->count++;

    if (parse_ok_out) { *parse_ok_out = parse_ok; }
    if (open_rc_out)  { *open_rc_out  = open_rc; }
    if (flags_out)    { *flags_out    = flags; }
    if (frames_out)   { *frames_out   = frame_count; }
    if (rots_out)     { *rots_out     = rotations; }
    if (static_lenient_out) { *static_lenient_out = static_lenient; }
    return 1;
}

/* Callback for objaid file existence probe */
static int vfs_exists_probe(void *user, const char *path)
{
    arc_vfs *v = (arc_vfs *)user;
    if (!v || !path) { return 0; }
    return arc_vfs_exists(v, path);
}

typedef struct {
    uint64_t count;
    uint64_t key_ok;
    uint64_t key_missing;
    uint64_t table_missing;
    uint64_t file_exists;
    uint64_t parse_ok;
    uint64_t frame_oob;
    uint64_t rotation_oob;
    uint64_t static_rotation_collapsed;
    uint64_t static_lenient;
    uint64_t invalid_art_type;
} nibble_stats;

int census_objart(arc_vfs *v)
{
    if (!v) { return 1; }

    map_collector mc;
    if (mapload_collect_maps(v, &mc) != 0) {
        fprintf(stderr, "arcport-fmt census objart: failed to collect maps\n");
        return 1;
    }

    arc_map_source ms = arc_map_source_vfs(v);
    if (!ms.read) {
        mapload_collector_free(&mc);
        return 1;
    }

    arc_proto_registry *pr = arc_proto_registry_new(ms, NULL, NULL);
    if (!pr) {
        arc_map_source_vfs_free(&ms);
        mapload_collector_free(&mc);
        return 1;
    }

    arc_objaid_tables tables;
    if (arc_objaid_tables_init(&tables, ms) != ARC_FMT_OK) {
        arc_proto_registry_free(pr);
        arc_map_source_vfs_free(&ms);
        mapload_collector_free(&mc);
        return 1;
    }

    path_set distinct_all;
    path_set distinct_missing;
    path_set distinct_parse_fail;
    art_cache ac;
    if (path_set_init(&distinct_all, 1024) != 0 ||
        path_set_init(&distinct_missing, 512) != 0 ||
        path_set_init(&distinct_parse_fail, 512) != 0 ||
        art_cache_init(&ac, 1024) != 0) {
        fprintf(stderr, "arcport-fmt census objart: out of memory initializing sets\n");
        path_set_free(&distinct_all);
        path_set_free(&distinct_missing);
        path_set_free(&distinct_parse_fail);
        art_cache_free(&ac);
        arc_objaid_tables_free(&tables);
        arc_proto_registry_free(pr);
        arc_map_source_vfs_free(&ms);
        mapload_collector_free(&mc);
        return 1;
    }

    uint64_t total_objects = 0;
    uint64_t skipped_destroyed = 0;
    uint64_t skipped_off = 0;
    uint64_t skipped_dont_draw = 0;
    uint64_t skipped_invisible = 0;
    uint64_t skipped_inventory = 0;
    uint64_t skipped_total = 0;
    uint64_t skipped_null_aid = 0;
    uint64_t skipped_no_location = 0;
    uint64_t field_errors = 0;
    uint64_t total_invalid_art_type = 0;
    uint64_t parse_fail_by_code[16] = {0};
    int oom = 0;

    nibble_stats nibbles[16];
    memset(nibbles, 0, sizeof nibbles);

    uint64_t per_object_type[ARC_OBJ_TYPE_COUNT];
    memset(per_object_type, 0, sizeof per_object_type);
    uint64_t invalid_object_types = 0;

    size_t sec_read_fail = 0;
    size_t sec_parse_fail = 0;
    size_t mob_read_fail = 0;
    size_t mob_parse_fail = 0;

    for (size_t mi = 0; mi < mc.count; mi++) {
        const map_entry *me = &mc.maps[mi];

        /* 1. Walk SEC objects */
        for (size_t si = 0; si < me->sec_count; si++) {
            size_t sec_bytes_len = 0;
            void *sec_raw = arc_vfs_read(v, me->sec_paths[si], &sec_bytes_len, NULL, 0);
            if (!sec_raw) {
                sec_read_fail++;
                continue;
            }

            arc_sec *sec = NULL;
            if (arc_sec_parse((const uint8_t *)sec_raw, sec_bytes_len, NULL, NULL, &sec) != ARC_FMT_OK || !sec) {
                sec_parse_fail++;
                if (sec) { arc_sec_free(sec); }
                free(sec_raw);
                continue;
            }

            size_t sec_base_len = 0;
            const uint8_t *sec_base = arc_sec_bytes(sec, &sec_base_len);
            size_t nobjs = arc_sec_object_count(sec);
            for (size_t oi = 0; oi < nobjs; oi++) {
                arc_obj obj;
                if (arc_sec_object_at(sec, oi, &obj) != ARC_FMT_OK) {
                    continue;
                }

                total_objects++;

                arc_map_obj_fields fields;
                int f_rc = arc_map_resolve_obj_fields(pr, &obj, sec_base, sec_base_len, &fields);
                if (f_rc != 0) {
                    field_errors++;
                    skipped_total++;
                    continue;
                }

                if (!fields.location_present) {
                    skipped_no_location++;
                    skipped_total++;
                    continue;
                }

                if (!fields.aid_resolved || fields.aid == 0) {
                    skipped_null_aid++;
                    skipped_total++;
                    continue;
                }

                if (fields.object_type < ARC_OBJ_TYPE_COUNT) {
                    per_object_type[fields.object_type]++;
                } else {
                    invalid_object_types++;
                }

                if (fields.object_flags & ARC_OBJ_FLAG_DESTROYED) { skipped_destroyed++; }
                if (fields.object_flags & ARC_OBJ_FLAG_OFF)       { skipped_off++; }
                if (fields.object_flags & ARC_OBJ_FLAG_DONT_DRAW)  { skipped_dont_draw++; }
                if (fields.object_flags & ARC_OBJ_FLAG_INVISIBLE)  { skipped_invisible++; }
                if (fields.object_flags & ARC_OBJ_FLAG_INVENTORY)  { skipped_inventory++; }
                if (fields.is_not_drawn) { skipped_total++; }

                uint8_t nibble = (uint8_t)((fields.aid >> 28) & 0xFu);
                nibbles[nibble].count++;

                if (nibble > 14) {
                    nibbles[nibble].invalid_art_type++;
                    total_invalid_art_type++;
                    continue;
                }

                arc_objaid_result res;
                int rc = arc_objaid_resolve(&tables, fields.aid, vfs_exists_probe, v, &res);

                if (res.table_missing) {
                    nibbles[nibble].table_missing++;
                }

                if (rc == ARC_FMT_OK && res.key_found) {
                    nibbles[nibble].key_ok++;
                    if (path_set_insert(&distinct_all, res.path) < 0) {
                        oom = 1;
                        break;
                    }

                    if (res.file_exists) {
                        nibbles[nibble].file_exists++;

                        int parse_ok = 0;
                        int open_rc = 0;
                        uint32_t flags = 0;
                        uint32_t frame_count = 0;
                        uint32_t rotations = 0;
                        int static_lenient = 0;
                        if (art_cache_lookup(&ac, v, res.path, &parse_ok, &open_rc, &flags, &frame_count, &rotations, &static_lenient) < 0) {
                            oom = 1;
                            break;
                        }

                        if (parse_ok) {
                            nibbles[nibble].parse_ok++;
                            if (static_lenient) {
                                nibbles[nibble].static_lenient++;
                            }
                            if (res.frame_index >= frame_count) {
                                nibbles[nibble].frame_oob++;
                            }

                            int is_static = (flags & ARC_ART_FLAG_STATIC) != 0;
                            uint32_t eff_rot_count = is_static ? 1u : 8u;
                            uint32_t stored_dir = res.rotation % eff_rot_count;

                            if (is_static && res.rotation != 0) {
                                nibbles[nibble].static_rotation_collapsed++;
                            }

                            if (stored_dir >= rotations) {
                                nibbles[nibble].rotation_oob++;
                            }
                        } else {
                            if (open_rc < 0 && -open_rc < 16) {
                                parse_fail_by_code[-open_rc]++;
                            }
                            if (path_set_insert(&distinct_parse_fail, res.path) < 0) {
                                oom = 1;
                                break;
                            }
                        }
                    } else {
                        if (path_set_insert(&distinct_missing, res.path) < 0) {
                            oom = 1;
                            break;
                        }
                    }
                } else {
                    nibbles[nibble].key_missing++;
                }
            }

            arc_sec_free(sec);
            free(sec_raw);
            if (oom) { break; }
        }
        if (oom) { break; }

        /* 2. Walk MOB objects */
        for (size_t mbi = 0; mbi < me->mob_count; mbi++) {
            size_t mob_bytes_len = 0;
            void *mob_raw = arc_vfs_read(v, me->mob_paths[mbi], &mob_bytes_len, NULL, 0);
            if (!mob_raw) {
                mob_read_fail++;
                continue;
            }

            arc_mob *mob = NULL;
            if (arc_mob_parse((const uint8_t *)mob_raw, mob_bytes_len, NULL, NULL, &mob) != ARC_FMT_OK || !mob) {
                mob_parse_fail++;
                if (mob) { arc_mob_free(mob); }
                free(mob_raw);
                continue;
            }

            total_objects++;

            size_t mob_base_len = 0;
            const uint8_t *mob_base = arc_mob_bytes(mob, &mob_base_len);
            const arc_obj *mobj = arc_mob_object(mob);
            arc_map_obj_fields fields;
            int f_rc = arc_map_resolve_obj_fields(pr, mobj, mob_base, mob_base_len, &fields);
            if (f_rc != 0) {
                field_errors++;
                skipped_total++;
                arc_mob_free(mob);
                free(mob_raw);
                continue;
            }

            if (!fields.location_present) {
                skipped_no_location++;
                skipped_total++;
                arc_mob_free(mob);
                free(mob_raw);
                continue;
            }

            if (!fields.aid_resolved || fields.aid == 0) {
                skipped_null_aid++;
                skipped_total++;
                arc_mob_free(mob);
                free(mob_raw);
                continue;
            }

            if (fields.object_type < ARC_OBJ_TYPE_COUNT) {
                per_object_type[fields.object_type]++;
            } else {
                invalid_object_types++;
            }

            if (fields.object_flags & ARC_OBJ_FLAG_DESTROYED) { skipped_destroyed++; }
            if (fields.object_flags & ARC_OBJ_FLAG_OFF)       { skipped_off++; }
            if (fields.object_flags & ARC_OBJ_FLAG_DONT_DRAW)  { skipped_dont_draw++; }
            if (fields.object_flags & ARC_OBJ_FLAG_INVISIBLE)  { skipped_invisible++; }
            if (fields.object_flags & ARC_OBJ_FLAG_INVENTORY)  { skipped_inventory++; }
            if (fields.is_not_drawn) { skipped_total++; }

            uint8_t nibble = (uint8_t)((fields.aid >> 28) & 0xFu);
            nibbles[nibble].count++;

            if (nibble > 14) {
                nibbles[nibble].invalid_art_type++;
                total_invalid_art_type++;
                arc_mob_free(mob);
                free(mob_raw);
                continue;
            }

            arc_objaid_result res;
            int rc = arc_objaid_resolve(&tables, fields.aid, vfs_exists_probe, v, &res);

            if (res.table_missing) {
                nibbles[nibble].table_missing++;
            }

            if (rc == ARC_FMT_OK && res.key_found) {
                nibbles[nibble].key_ok++;
                if (path_set_insert(&distinct_all, res.path) < 0) {
                    oom = 1;
                    arc_mob_free(mob);
                    free(mob_raw);
                    break;
                }

                if (res.file_exists) {
                    nibbles[nibble].file_exists++;

                    int parse_ok = 0;
                    int open_rc = 0;
                    uint32_t flags = 0;
                    uint32_t frame_count = 0;
                    uint32_t rotations = 0;
                    int static_lenient = 0;
                    if (art_cache_lookup(&ac, v, res.path, &parse_ok, &open_rc, &flags, &frame_count, &rotations, &static_lenient) < 0) {
                        oom = 1;
                        arc_mob_free(mob);
                        free(mob_raw);
                        break;
                    }

                    if (parse_ok) {
                        nibbles[nibble].parse_ok++;
                        if (static_lenient) {
                            nibbles[nibble].static_lenient++;
                        }
                        if (res.frame_index >= frame_count) {
                            nibbles[nibble].frame_oob++;
                        }

                        int is_static = (flags & ARC_ART_FLAG_STATIC) != 0;
                        uint32_t eff_rot_count = is_static ? 1u : 8u;
                        uint32_t stored_dir = res.rotation % eff_rot_count;

                        if (is_static && res.rotation != 0) {
                            nibbles[nibble].static_rotation_collapsed++;
                        }

                        if (stored_dir >= rotations) {
                            nibbles[nibble].rotation_oob++;
                        }
                    } else {
                        if (open_rc < 0 && -open_rc < 16) {
                            parse_fail_by_code[-open_rc]++;
                        }
                        if (path_set_insert(&distinct_parse_fail, res.path) < 0) {
                            oom = 1;
                            arc_mob_free(mob);
                            free(mob_raw);
                            break;
                        }
                    }
                } else {
                    if (path_set_insert(&distinct_missing, res.path) < 0) {
                        oom = 1;
                        arc_mob_free(mob);
                        free(mob_raw);
                        break;
                    }
                }
            } else {
                nibbles[nibble].key_missing++;
            }

            arc_mob_free(mob);
            free(mob_raw);
        }
        if (oom) { break; }
    }

    /* Print aggregate stats only (no names, no paths, no raw u32 values) */
    uint64_t drawn_objects = (total_objects >= skipped_total) ? (total_objects - skipped_total) : 0;
    printf("census objart: total_objects=%llu drawn_objects=%llu skipped_total=%llu\n",
           (unsigned long long)total_objects,
           (unsigned long long)drawn_objects,
           (unsigned long long)skipped_total);

    printf("census objart: skipped_flags destroyed=%llu off=%llu dont_draw=%llu invisible=%llu inventory=%llu\n",
           (unsigned long long)skipped_destroyed,
           (unsigned long long)skipped_off,
           (unsigned long long)skipped_dont_draw,
           (unsigned long long)skipped_invisible,
           (unsigned long long)skipped_inventory);

    printf("census objart: skipped_objects skipped_null_aid=%llu skipped_no_location=%llu field_errors=%llu\n",
           (unsigned long long)skipped_null_aid,
           (unsigned long long)skipped_no_location,
           (unsigned long long)field_errors);

    printf("census objart: object_types (type=count):");
    for (int t = 0; t < (int)ARC_OBJ_TYPE_COUNT; t++) {
        if (per_object_type[t] > 0) {
            printf(" (%d=%llu)", t, (unsigned long long)per_object_type[t]);
        }
    }
    printf("\n");
    printf("census objart: invalid_unknown_types=%llu\n", (unsigned long long)invalid_object_types);
    printf("census objart: invalid_art_type=%llu\n", (unsigned long long)total_invalid_art_type);

    for (int n = 0; n < 16; n++) {
        if (nibbles[n].count > 0 || n == 1 || n == 2 || n == 3 || n == 4 || n == 6 || n == 7) {
            printf("census objart: nibble %d: count=%llu key_ok=%llu key_missing=%llu table_missing=%llu file_exists=%llu parse_ok=%llu frame_oob=%llu rotation_oob=%llu static_rotation_collapsed=%llu invalid_art_type=%llu\n",
                   n,
                   (unsigned long long)nibbles[n].count,
                   (unsigned long long)nibbles[n].key_ok,
                   (unsigned long long)nibbles[n].key_missing,
                   (unsigned long long)nibbles[n].table_missing,
                   (unsigned long long)nibbles[n].file_exists,
                   (unsigned long long)nibbles[n].parse_ok,
                   (unsigned long long)nibbles[n].frame_oob,
                   (unsigned long long)nibbles[n].rotation_oob,
                   (unsigned long long)nibbles[n].static_rotation_collapsed,
                   (unsigned long long)nibbles[n].invalid_art_type);
        }
    }

    size_t distinct_total = distinct_all.count;
    size_t distinct_miss = distinct_missing.count;
    printf("census objart: distinct_keys total=%zu missing=%zu\n",
           distinct_total, distinct_miss);

    uint64_t total_static_lenient = 0;
    for (int n = 0; n < 16; n++) {
        total_static_lenient += nibbles[n].static_lenient;
    }
    printf("census objart: static_lenient total=%llu", (unsigned long long)total_static_lenient);
    if (total_static_lenient > 0) {
        printf(" (nibble=count):");
        for (int n = 0; n < 16; n++) {
            if (nibbles[n].static_lenient > 0) {
                printf(" (%d=%llu)", n, (unsigned long long)nibbles[n].static_lenient);
            }
        }
    }
    printf("\n");

    printf("census objart: parse_failures distinct_parse_fail_files=%zu (code=count):",
           distinct_parse_fail.count);
    for (int c = 1; c < 16; c++) {
        if (parse_fail_by_code[c] > 0) {
            printf(" (%d=%llu)", -c, (unsigned long long)parse_fail_by_code[c]);
        }
    }
    printf("\n");

    path_set_free(&distinct_all);
    path_set_free(&distinct_missing);
    path_set_free(&distinct_parse_fail);
    art_cache_free(&ac);
    arc_objaid_tables_free(&tables);
    arc_proto_registry_free(pr);
    arc_map_source_vfs_free(&ms);
    mapload_collector_free(&mc);

    if (oom) {
        fprintf(stderr, "arcport-fmt census objart: out of memory during census\n");
        return 1;
    }

    if (sec_read_fail > 0 || sec_parse_fail > 0 || mob_read_fail > 0 || mob_parse_fail > 0) {
        fprintf(stderr, "arcport-fmt census objart: encountered sector or mob load or parse failures\n");
        return 1;
    }

    return 0;
}
