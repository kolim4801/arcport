/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SEC per-tile ArtID and tilebits census (B-097, D-109).
 *
 * Scans every resolved .sec file across all roots in the VFS:
 *   - Type nibble histogram (bits 28..31)
 *   - Pure decode via tileaid with aggregate per-field value range histograms
 *   - Tile name table loaded from art\tile\tilename.mes
 *   - Key resolution (key_ok, key_missing, decode_invalid) over distinct keys
 *     and over all tiles
 *   - key_missing breakdown (num1_oor, num2_oor, both_oor, art_missing)
 *   - ART reader validation (art_parse_ok, art_parse_fail) on existing tile arts
 *
 * Aggregate-only output: strictly counts, with no paths, names, raw u32 values,
 * or path separators in stdout.
 */
#include "tilebits.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/tileaid.h"
#include "fmt/art.h"
#include "fmt/fmt.h"
#include "fmt/mes.h"
#include "fmt/sec.h"

typedef enum {
    OUTCOME_KEY_OK = 0,
    OUTCOME_KEY_MISSING_ART,
    OUTCOME_KEY_MISSING_NUM1_OOR,
    OUTCOME_KEY_MISSING_NUM2_OOR,
    OUTCOME_KEY_MISSING_BOTH_OOR,
    OUTCOME_DECODE_INVALID
} tile_outcome;

/* ---- String hash set for canonical art paths ----------------------------- */

typedef struct path_set_entry {
    char *path;
    uint32_t hash;
} path_set_entry;

typedef struct path_set {
    path_set_entry *entries;
    size_t cap;
    size_t count;
} path_set;

static uint32_t hash_path_ci(const char *s)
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

static int path_strcasecmp(const char *a, const char *b)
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
    /* Ensure power of 2 */
    size_t p = 16;
    while (p < cap) { p <<= 1; }
    ps->cap = p;
    ps->count = 0;
    ps->entries = (path_set_entry *)calloc(ps->cap, sizeof(path_set_entry));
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
    memset(ps, 0, sizeof(*ps));
}

static int path_set_grow(path_set *ps);

/* Returns 1 if path was newly inserted, 0 if already present, -1 on alloc error */
static int path_set_insert(path_set *ps, const char *path)
{
    if (!ps || !path) { return -1; }
    if (ps->count * 2 >= ps->cap) {
        if (path_set_grow(ps) != 0) { return -1; }
    }

    uint32_t h = hash_path_ci(path);
    size_t mask = ps->cap - 1;
    size_t idx = h & mask;

    while (ps->entries[idx].path != NULL) {
        if (ps->entries[idx].hash == h && path_strcasecmp(ps->entries[idx].path, path) == 0) {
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

static int path_set_grow(path_set *ps)
{
    size_t old_cap = ps->cap;
    path_set_entry *old_entries = ps->entries;

    size_t new_cap = old_cap * 2;
    path_set_entry *new_entries = (path_set_entry *)calloc(new_cap, sizeof(path_set_entry));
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
    return 0;
}

/* ---- Frame count histogram for resolved tile arts ------------------------ */

typedef struct frame_hist_entry {
    uint32_t frames;
    size_t   count;
} frame_hist_entry;

typedef struct frame_hist {
    frame_hist_entry *entries;
    size_t count;
    size_t cap;
} frame_hist;

static void frame_hist_init(frame_hist *h)
{
    memset(h, 0, sizeof(*h));
}

static void frame_hist_free(frame_hist *h)
{
    if (h && h->entries) {
        free(h->entries);
        memset(h, 0, sizeof(*h));
    }
}

static int frame_hist_add(frame_hist *h, uint32_t frames)
{
    if (!h) { return -1; }
    for (size_t i = 0; i < h->count; i++) {
        if (h->entries[i].frames == frames) {
            h->entries[i].count++;
            return 0;
        }
    }
    if (h->count >= h->cap) {
        size_t new_cap = (h->cap == 0) ? 8 : h->cap * 2;
        frame_hist_entry *new_entries = (frame_hist_entry *)realloc(h->entries, new_cap * sizeof(frame_hist_entry));
        if (!new_entries) { return -1; }
        h->entries = new_entries;
        h->cap = new_cap;
    }
    size_t pos = 0;
    while (pos < h->count && h->entries[pos].frames < frames) {
        pos++;
    }
    for (size_t i = h->count; i > pos; i--) {
        h->entries[i] = h->entries[i - 1];
    }
    h->entries[pos].frames = frames;
    h->entries[pos].count = 1;
    h->count++;
    return 0;
}

/* ---- u32 hash map for tile evaluation caching & deduplication ----------- */

typedef struct u32_map_entry {
    uint32_t key;
    uint8_t  val;
    uint8_t  used;
} u32_map_entry;

typedef struct u32_map {
    u32_map_entry *entries;
    size_t cap;
    size_t count;
} u32_map;

static int u32_map_init(u32_map *m, size_t cap)
{
    size_t p = 16;
    while (p < cap) { p <<= 1; }
    m->cap = p;
    m->count = 0;
    m->entries = (u32_map_entry *)calloc(m->cap, sizeof(u32_map_entry));
    return m->entries ? 0 : -1;
}

static void u32_map_free(u32_map *m)
{
    if (m && m->entries) {
        free(m->entries);
        memset(m, 0, sizeof(*m));
    }
}

static int u32_map_grow(u32_map *m)
{
    size_t old_cap = m->cap;
    u32_map_entry *old_entries = m->entries;

    size_t new_cap = old_cap * 2;
    u32_map_entry *new_entries = (u32_map_entry *)calloc(new_cap, sizeof(u32_map_entry));
    if (!new_entries) { return -1; }

    m->entries = new_entries;
    m->cap = new_cap;
    m->count = 0;

    size_t mask = new_cap - 1;
    for (size_t i = 0; i < old_cap; i++) {
        if (old_entries[i].used) {
            uint32_t k = old_entries[i].key;
            size_t idx = (k * 2654435761u) & mask;
            while (m->entries[idx].used) {
                idx = (idx + 1) & mask;
            }
            m->entries[idx] = old_entries[i];
            m->count++;
        }
    }

    free(old_entries);
    return 0;
}

/* Find entry in map. Returns pointer to entry or NULL. */
static u32_map_entry *u32_map_find(u32_map *m, uint32_t key)
{
    if (m->count == 0) { return NULL; }
    size_t mask = m->cap - 1;
    size_t idx = (key * 2654435761u) & mask;
    while (m->entries[idx].used) {
        if (m->entries[idx].key == key) {
            return &m->entries[idx];
        }
        idx = (idx + 1) & mask;
    }
    return NULL;
}

/* Insert or update. Returns pointer to entry or NULL on error. */
static u32_map_entry *u32_map_insert(u32_map *m, uint32_t key, uint8_t val)
{
    if (m->count * 2 >= m->cap) {
        if (u32_map_grow(m) != 0) { return NULL; }
    }
    size_t mask = m->cap - 1;
    size_t idx = (key * 2654435761u) & mask;
    while (m->entries[idx].used) {
        if (m->entries[idx].key == key) {
            m->entries[idx].val = val;
            return &m->entries[idx];
        }
        idx = (idx + 1) & mask;
    }
    m->entries[idx].key = key;
    m->entries[idx].val = val;
    m->entries[idx].used = 1;
    m->count++;
    return &m->entries[idx];
}

/* ---- Context for tilebits census ---------------------------------------- */

typedef struct tilebits_census_ctx {
    arc_vfs *v;
    arc_tile_table table;
    int table_loaded;
    arc_facade_table facade_table;
    int facade_table_loaded;
    arc_tile_tables tables;
    int fatal_error;

    size_t total_sectors;
    uint64_t total_tiles;

    /* Sector files status */
    size_t sec_read_fail;
    size_t sec_parse_fail;
    size_t sectors_without_tiles;

    /* Type nibble histogram (bits 28..31) */
    uint64_t type_nibble_hist[16];

    /* Invalid type nibble breakdown (nibble != 0 and nibble != 11) */
    uint64_t invalid_nibble_count[16];
    uint64_t invalid_nibble_bits[16][28];

    /* Per-field histograms over all tiles */
    uint64_t num1_hist[64];
    uint64_t num2_hist[64];
    uint64_t raw_edge_hist[16];
    uint64_t raw_frame_hist[8];
    uint64_t tile_type_hist[2];
    uint64_t flip1_hist[2];
    uint64_t flip2_hist[2];
    uint64_t reserved_hist[32];
    uint64_t mirrored_hist[2];

    /* Tile outcome caching by raw u32 */
    u32_map tile_cache;

    /* Distinct tracking sets for Type 0 */
    path_set built_paths;  /* Distinct successfully built art path strings */
    u32_map  oor_tuples;   /* Distinct out-of-range tuples */
    u32_map  invalid_u32;  /* Distinct decode_invalid raw u32 values */

    /* Counts over all tiles (Type 0) */
    struct {
        uint64_t total;
        uint64_t key_ok;
        uint64_t key_missing;
        uint64_t art_missing;
        uint64_t num1_oor;
        uint64_t num2_oor;
        uint64_t both_oor;
        uint64_t decode_invalid;
    } all_tiles;

    /* Counts over distinct keys (Type 0) */
    struct {
        size_t key_ok;
        size_t key_missing;
        size_t art_missing;
        size_t num1_oor;
        size_t num2_oor;
        size_t both_oor;
        size_t decode_invalid;
    } distinct_keys;

    /* Type-0 missing keys breakdown (distinct) */
    struct {
        size_t transition;
        size_t solid;
        size_t indoor;
        size_t mirrored;
        size_t not_mirrored;
    } type0_missing_classes;
    size_t type0_missing_edges[16];

    /* Type-0 fallback resolution counts */
    struct {
        size_t distinct_alternate;
        size_t distinct_inverse;
        size_t distinct_base;
        size_t distinct_total;
        uint64_t tiles_alternate;
        uint64_t tiles_inverse;
        uint64_t tiles_base;
        uint64_t tiles_total;
    } fallback;

    /* ART reader validation on distinct existing tiles (Type 0) */
    size_t art_parse_ok;
    size_t art_parse_fail;
    frame_hist tile_frames_hist;
    path_set fallback_paths;

    /* Facade (Type 11) statistics */
    uint8_t facade_numbers_seen[64]; /* 512 bits */
    uint8_t facade_missing_num_seen[64]; /* 512 bits */
    unsigned facade_number_distinct;
    unsigned facade_number_min;
    unsigned facade_number_max;
    int facade_number_any;
    unsigned facade_frame_min;
    unsigned facade_frame_max;
    int facade_frame_any;
    uint64_t facade_tile_type_indoor;
    uint64_t facade_tile_type_outdoor;

    /* Facade frame check (B-098 fix1) */
    int32_t  facade_num_frame_count[512];
    uint32_t facade_art_frame_count_min;
    uint32_t facade_art_frame_count_max;
    int      facade_art_frame_count_seen;
    size_t   facade_words_frame_ok;
    size_t   facade_words_frame_oob;

    u32_map facade_cache;
    path_set facade_built_paths;

    struct {
        size_t total;
        size_t ok;
        size_t missing;
    } facade_words_distinct;

    struct {
        size_t total;
        size_t key_ok;
        size_t key_missing;
    } facade_keys_distinct;

    struct {
        uint64_t total;
        uint64_t key_ok;
        uint64_t key_missing;
    } facade_all_tiles;

    size_t facade_art_parse_ok;
    size_t facade_art_parse_fail;
} tilebits_census_ctx;

static void cleanup_census_ctx(tilebits_census_ctx *ctx)
{
    u32_map_free(&ctx->tile_cache);
    path_set_free(&ctx->built_paths);
    path_set_free(&ctx->fallback_paths);
    frame_hist_free(&ctx->tile_frames_hist);
    u32_map_free(&ctx->oor_tuples);
    u32_map_free(&ctx->invalid_u32);

    u32_map_free(&ctx->facade_cache);
    path_set_free(&ctx->facade_built_paths);
}

static void evaluate_facade_u32(tilebits_census_ctx *ctx, const arc_facade_aid *faid, uint32_t raw, int *out_ok)
{
    (void)raw;
    /* 1. Name lookup in facade table */
    arc_facade_name_info finfo = {0};
    int r = arc_facade_table_lookup(&ctx->facade_table, faid->facade_number, &finfo);
    if (r != ARC_FMT_OK || !finfo.name || !finfo.name[0]) {
        *out_ok = 0;
        size_t b_idx = faid->facade_number / 8;
        uint8_t b_mask = (uint8_t)(1u << (faid->facade_number % 8));
        if (!(ctx->facade_missing_num_seen[b_idx] & b_mask)) {
            ctx->facade_missing_num_seen[b_idx] |= b_mask;
            ctx->facade_keys_distinct.total++;
            ctx->facade_keys_distinct.key_missing++;
        }
        return;
    }

    /* 2. Build canonical facade art key */
    char art_path[ARC_TILE_PATH_MAX_LEN];
    int rc = arc_facade_aid_build_key(faid, arc_facade_table_lookup, &ctx->facade_table, art_path, sizeof art_path);
    if (rc != ARC_FMT_OK) {
        if (rc == ARC_FMT_EINVAL) {
            fprintf(stderr, "arcport-fmt: facade art key path buffer overflow\n");
            ctx->fatal_error = 1;
            return;
        }
        *out_ok = 0;
        return;
    }

    /* 3. Check VFS existence */
    int exists = arc_vfs_exists(ctx->v, art_path);
    *out_ok = exists ? 1 : 0;

    /* 4. Track distinct path */
    int path_new = path_set_insert(&ctx->facade_built_paths, art_path);
    if (path_new < 0) {
        ctx->fatal_error = 1;
        return;
    }
    if (path_new == 1) {
        ctx->facade_keys_distinct.total++;
        if (exists) {
            ctx->facade_keys_distinct.key_ok++;
            size_t art_len = 0;
            char read_err[256];
            void *art_buf = arc_vfs_read(ctx->v, art_path, &art_len, read_err, sizeof read_err);
            if (art_buf) {
                arc_art a;
                if (arc_art_open((const uint8_t *)art_buf, art_len, &a) == ARC_FMT_OK) {
                    ctx->facade_art_parse_ok++;
                    ctx->facade_num_frame_count[faid->facade_number] = (int32_t)a.hdr.frames;
                    if (!ctx->facade_art_frame_count_seen || a.hdr.frames < ctx->facade_art_frame_count_min) {
                        ctx->facade_art_frame_count_min = a.hdr.frames;
                    }
                    if (!ctx->facade_art_frame_count_seen || a.hdr.frames > ctx->facade_art_frame_count_max) {
                        ctx->facade_art_frame_count_max = a.hdr.frames;
                    }
                    ctx->facade_art_frame_count_seen = 1;
                } else {
                    ctx->facade_art_parse_fail++;
                    ctx->facade_num_frame_count[faid->facade_number] = -2;
                }
                free(art_buf);
            } else {
                ctx->facade_art_parse_fail++;
                ctx->facade_num_frame_count[faid->facade_number] = -2;
            }
        } else {
            ctx->facade_keys_distinct.key_missing++;
            ctx->facade_num_frame_count[faid->facade_number] = -3;
        }
    } else {
        if (exists && ctx->facade_num_frame_count[faid->facade_number] == -1) {
            size_t art_len = 0;
            char read_err[256];
            void *art_buf = arc_vfs_read(ctx->v, art_path, &art_len, read_err, sizeof read_err);
            if (art_buf) {
                arc_art a;
                if (arc_art_open((const uint8_t *)art_buf, art_len, &a) == ARC_FMT_OK) {
                    ctx->facade_num_frame_count[faid->facade_number] = (int32_t)a.hdr.frames;
                } else {
                    ctx->facade_num_frame_count[faid->facade_number] = -2;
                }
                free(art_buf);
            } else {
                ctx->facade_num_frame_count[faid->facade_number] = -2;
            }
        }
    }

    if (ctx->facade_num_frame_count[faid->facade_number] >= 0) {
        uint32_t fc = (uint32_t)ctx->facade_num_frame_count[faid->facade_number];
        if (faid->frame < fc) {
            ctx->facade_words_frame_ok++;
        } else {
            ctx->facade_words_frame_oob++;
        }
    }
}

static void evaluate_tile_u32(tilebits_census_ctx *ctx, const arc_tile_aid *aid, uint32_t raw, tile_outcome *out, uint8_t *fb_out)
{
    (void)raw;
    *fb_out = 0;
    /* Check name lookups against table */
    arc_tile_name_info info1 = {0};
    arc_tile_name_info info2 = {0};
    int r1 = arc_tile_table_lookup(&ctx->table, aid->tile_type, aid->flippable1, aid->num1, &info1);
    int r2 = arc_tile_table_lookup(&ctx->table, aid->tile_type, aid->flippable2, aid->num2, &info2);

    int num1_ok = (r1 == ARC_FMT_OK && info1.name && info1.name[0]);
    int num2_ok = (r2 == ARC_FMT_OK && info2.name && info2.name[0]);

    if (!num1_ok || !num2_ok) {
        uint32_t oor_tuple = ((uint32_t)aid->tile_type << 16) |
                             ((uint32_t)aid->flippable1 << 15) |
                             ((uint32_t)aid->flippable2 << 14) |
                             ((uint32_t)aid->num1 << 7) |
                             ((uint32_t)aid->num2);

        int is_new_oor = (u32_map_find(&ctx->oor_tuples, oor_tuple) == NULL);
        if (is_new_oor) {
            if (!u32_map_insert(&ctx->oor_tuples, oor_tuple, 1)) {
                ctx->fatal_error = 1;
                return;
            }
        }

        uint8_t edge = arc_tile_aid_decoded_edge(aid);
        int is_indoor = (aid->tile_type == 0);
        int is_solid = (aid->tile_type == 1 && (edge == 0 || edge == 15 ||
                        (aid->num1 == aid->num2 && aid->flippable1 == aid->flippable2)));
        int is_trans = (aid->tile_type == 1 && !is_solid);

        if (is_trans) { ctx->type0_missing_classes.transition++; }
        else if (is_solid) { ctx->type0_missing_classes.solid++; }
        else if (is_indoor) { ctx->type0_missing_classes.indoor++; }

        if (aid->mirrored) { ctx->type0_missing_classes.mirrored++; }
        else { ctx->type0_missing_classes.not_mirrored++; }

        ctx->type0_missing_edges[aid->raw_edge]++;

        if (!num1_ok && !num2_ok) {
            *out = OUTCOME_KEY_MISSING_BOTH_OOR;
            if (is_new_oor) {
                ctx->distinct_keys.both_oor++;
                ctx->distinct_keys.key_missing++;
            }
        } else if (!num1_ok) {
            *out = OUTCOME_KEY_MISSING_NUM1_OOR;
            if (is_new_oor) {
                ctx->distinct_keys.num1_oor++;
                ctx->distinct_keys.key_missing++;
            }
        } else {
            *out = OUTCOME_KEY_MISSING_NUM2_OOR;
            if (is_new_oor) {
                ctx->distinct_keys.num2_oor++;
                ctx->distinct_keys.key_missing++;
            }
        }
        return;
    }

    /* Both names in range: build canonical art key */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
    _Static_assert(ARC_TILE_PATH_MAX_LEN >= sizeof("art\\tile\\.art") + 2 * ARC_TILE_NAME_MAX_LEN + 2,
                   "art_path buffer size must accommodate worst-case tile key");
#endif
    char art_path[ARC_TILE_PATH_MAX_LEN];
    arc_tile_key_branch branch = ARC_TILE_KEY_BRANCH_UNKNOWN;
    int rc = arc_tile_aid_build_key_ex(aid, arc_tile_table_lookup, &ctx->table, 0, &branch, art_path, sizeof art_path);
    if (rc != ARC_FMT_OK) {
        if (rc == ARC_FMT_EINVAL) {
            /* Path formatting or buffer capacity error: must never be reported as decode_invalid */
            fprintf(stderr, "arcport-fmt: tile art key path buffer overflow or invalid arguments\n");
            ctx->fatal_error = 1;
            return;
        }
        *out = OUTCOME_DECODE_INVALID;
        if (!u32_map_find(&ctx->invalid_u32, raw)) {
            if (!u32_map_insert(&ctx->invalid_u32, raw, 1)) {
                ctx->fatal_error = 1;
                return;
            }
            ctx->distinct_keys.decode_invalid++;
        }
        return;
    }

    /* Check existence in VFS */
    int exists = arc_vfs_exists(ctx->v, art_path);
    if (exists) {
        *out = OUTCOME_KEY_OK;
    } else {
        *out = OUTCOME_KEY_MISSING_ART;
        /* Evaluate fallbacks in order */
        char fb_path[ARC_TILE_PATH_MAX_LEN];
        if (arc_tile_aid_build_fallback_key(aid, arc_tile_table_lookup, &ctx->table,
                                            ARC_TILE_FALLBACK_ALTERNATE_EDGE,
                                            fb_path, sizeof fb_path) == ARC_FMT_OK &&
            arc_vfs_exists(ctx->v, fb_path)) {
            *fb_out = 1;
        } else if (arc_tile_aid_build_fallback_key(aid, arc_tile_table_lookup, &ctx->table,
                                                   ARC_TILE_FALLBACK_INVERSE_PAIR,
                                                   fb_path, sizeof fb_path) == ARC_FMT_OK &&
                   arc_vfs_exists(ctx->v, fb_path)) {
            *fb_out = 2;
        } else if (arc_tile_aid_build_fallback_key(aid, arc_tile_table_lookup, &ctx->table,
                                                   ARC_TILE_FALLBACK_BASE_NAME1,
                                                   fb_path, sizeof fb_path) == ARC_FMT_OK &&
                   arc_vfs_exists(ctx->v, fb_path)) {
            *fb_out = 3;
        } else if (arc_tile_aid_build_fallback_key(aid, arc_tile_table_lookup, &ctx->table,
                                                   ARC_TILE_FALLBACK_BASE_NAME2,
                                                   fb_path, sizeof fb_path) == ARC_FMT_OK &&
                   arc_vfs_exists(ctx->v, fb_path)) {
            *fb_out = 3;
        }

        if (*fb_out != 0) {
            int fb_new = path_set_insert(&ctx->fallback_paths, fb_path);
            if (fb_new < 0) {
                ctx->fatal_error = 1;
                return;
            }
        }

        /* Record reason class and edge for distinct missing raw word */
        if (branch == ARC_TILE_KEY_BRANCH_SOLID_EDGE15 ||
            branch == ARC_TILE_KEY_BRANCH_SOLID_SAME_STEM ||
            branch == ARC_TILE_KEY_BRANCH_SOLID_EDGE0) {
            ctx->type0_missing_classes.solid++;
        } else if (branch == ARC_TILE_KEY_BRANCH_TRANSITION ||
                   branch == ARC_TILE_KEY_BRANCH_INVERSE_TRANSITION) {
            ctx->type0_missing_classes.transition++;
        } else if (branch == ARC_TILE_KEY_BRANCH_INDOOR_BASE) {
            ctx->type0_missing_classes.indoor++;
        }

        if (aid->mirrored) { ctx->type0_missing_classes.mirrored++; }
        else { ctx->type0_missing_classes.not_mirrored++; }

        ctx->type0_missing_edges[aid->raw_edge]++;

        if (*fb_out == 1) {
            ctx->fallback.distinct_alternate++;
            ctx->fallback.distinct_total++;
        } else if (*fb_out == 2) {
            ctx->fallback.distinct_inverse++;
            ctx->fallback.distinct_total++;
        } else if (*fb_out == 3) {
            ctx->fallback.distinct_base++;
            ctx->fallback.distinct_total++;
        }
    }

    /* Track distinct built art key */
    int path_new = path_set_insert(&ctx->built_paths, art_path);
    if (path_new < 0) {
        ctx->fatal_error = 1;
        return;
    }
    if (path_new == 1) {
        if (exists) {
            ctx->distinct_keys.key_ok++;
            /* Validate with ART reader */
            size_t art_len = 0;
            char read_err[256];
            void *art_buf = arc_vfs_read(ctx->v, art_path, &art_len, read_err, sizeof read_err);
            if (art_buf) {
                arc_art a;
                if (arc_art_open((const uint8_t *)art_buf, art_len, &a) == ARC_FMT_OK) {
                    ctx->art_parse_ok++;
                    frame_hist_add(&ctx->tile_frames_hist, a.hdr.frames);
                } else {
                    ctx->art_parse_fail++;
                }
                free(art_buf);
            } else {
                ctx->art_parse_fail++;
            }
        } else {
            ctx->distinct_keys.art_missing++;
            ctx->distinct_keys.key_missing++;
        }
    }
}

static int process_tile(tilebits_census_ctx *ctx, uint32_t raw)
{
    ctx->total_tiles++;

    uint8_t nibble = (uint8_t)((raw >> ARC_TILE_AID_TYPE_SHIFT) & ARC_TILE_AID_TYPE_MASK);

    if (nibble == ARC_AID_TYPE_FACADE) {
        ctx->type_nibble_hist[ARC_AID_TYPE_FACADE]++;

        arc_facade_aid faid;
        if (arc_facade_aid_decode(raw, &faid) != ARC_FMT_OK) {
            ctx->all_tiles.total++;
            ctx->all_tiles.decode_invalid++;
            if (!u32_map_find(&ctx->invalid_u32, raw)) {
                if (!u32_map_insert(&ctx->invalid_u32, raw, 1)) {
                    ctx->fatal_error = 1;
                    return -1;
                }
                ctx->distinct_keys.decode_invalid++;
            }
            return 0;
        }

        /* Update facade field ranges & histograms */
        size_t byte_idx = faid.facade_number / 8;
        uint8_t bit_mask = (uint8_t)(1u << (faid.facade_number % 8));
        if (!(ctx->facade_numbers_seen[byte_idx] & bit_mask)) {
            ctx->facade_numbers_seen[byte_idx] |= bit_mask;
            ctx->facade_number_distinct++;
        }
        if (!ctx->facade_number_any || faid.facade_number < ctx->facade_number_min) {
            ctx->facade_number_min = faid.facade_number;
        }
        if (!ctx->facade_number_any || faid.facade_number > ctx->facade_number_max) {
            ctx->facade_number_max = faid.facade_number;
            ctx->facade_number_any = 1;
        }

        if (!ctx->facade_frame_any || faid.frame < ctx->facade_frame_min) {
            ctx->facade_frame_min = faid.frame;
        }
        if (!ctx->facade_frame_any || faid.frame > ctx->facade_frame_max) {
            ctx->facade_frame_max = faid.frame;
            ctx->facade_frame_any = 1;
        }

        if (faid.tile_type == 0) {
            ctx->facade_tile_type_indoor++;
        } else {
            ctx->facade_tile_type_outdoor++;
        }

        /* Look up in facade_cache */
        int is_ok = 0;
        u32_map_entry *entry = u32_map_find(&ctx->facade_cache, raw);
        if (entry) {
            is_ok = (int)entry->val;
        } else {
            evaluate_facade_u32(ctx, &faid, raw, &is_ok);
            if (ctx->fatal_error) { return -1; }
            if (!u32_map_insert(&ctx->facade_cache, raw, (uint8_t)is_ok)) {
                ctx->fatal_error = 1;
                return -1;
            }
            ctx->facade_words_distinct.total++;
            if (is_ok) {
                ctx->facade_words_distinct.ok++;
            } else {
                ctx->facade_words_distinct.missing++;
            }
        }

        /* Tally all facade tiles */
        ctx->facade_all_tiles.total++;
        if (is_ok) {
            ctx->facade_all_tiles.key_ok++;
        } else {
            ctx->facade_all_tiles.key_missing++;
        }
        return 0;
    }

    /* Decode fields for histograms */
    arc_tile_aid aid;
    int rc = arc_tile_aid_decode(raw, &aid);

    if (rc != ARC_FMT_OK) {
        ctx->type_nibble_hist[nibble]++;
        ctx->invalid_nibble_count[nibble]++;
        for (int b = 0; b < 28; b++) {
            if (raw & (1u << b)) {
                ctx->invalid_nibble_bits[nibble][b]++;
            }
        }

        ctx->all_tiles.total++;
        ctx->all_tiles.decode_invalid++;
        if (!u32_map_find(&ctx->invalid_u32, raw)) {
            if (!u32_map_insert(&ctx->invalid_u32, raw, 1)) {
                ctx->fatal_error = 1;
                return -1;
            }
            ctx->distinct_keys.decode_invalid++;
        }
        return 0;
    }

    /* Valid tile decode (art_type == 0): tally sub-field histograms */
    ctx->type_nibble_hist[0]++;
    ctx->num1_hist[aid.num1]++;
    ctx->num2_hist[aid.num2]++;
    ctx->raw_edge_hist[aid.raw_edge]++;
    ctx->raw_frame_hist[aid.raw_frame]++;
    ctx->tile_type_hist[aid.tile_type]++;
    ctx->flip1_hist[aid.flippable1]++;
    ctx->flip2_hist[aid.flippable2]++;
    ctx->reserved_hist[aid.reserved_bits]++;
    ctx->mirrored_hist[aid.mirrored]++;

    /* Look up or evaluate outcome */
    tile_outcome outcome;
    uint8_t fb_result = 0;
    u32_map_entry *entry = u32_map_find(&ctx->tile_cache, raw);
    if (entry) {
        outcome = (tile_outcome)(entry->val & 0x0F);
        fb_result = (uint8_t)(entry->val >> 4);
    } else {
        evaluate_tile_u32(ctx, &aid, raw, &outcome, &fb_result);
        if (ctx->fatal_error) { return -1; }
        uint8_t packed_val = (uint8_t)((uint8_t)outcome | (uint8_t)(fb_result << 4));
        if (!u32_map_insert(&ctx->tile_cache, raw, packed_val)) {
            ctx->fatal_error = 1;
            return -1;
        }
    }

    /* Tally all-tiles counters */
    ctx->all_tiles.total++;
    switch (outcome) {
    case OUTCOME_KEY_OK:
        ctx->all_tiles.key_ok++;
        break;
    case OUTCOME_KEY_MISSING_ART:
        ctx->all_tiles.key_missing++;
        ctx->all_tiles.art_missing++;
        if (fb_result == 1) {
            ctx->fallback.tiles_alternate++;
            ctx->fallback.tiles_total++;
        } else if (fb_result == 2) {
            ctx->fallback.tiles_inverse++;
            ctx->fallback.tiles_total++;
        } else if (fb_result == 3) {
            ctx->fallback.tiles_base++;
            ctx->fallback.tiles_total++;
        }
        break;
    case OUTCOME_KEY_MISSING_NUM1_OOR:
        ctx->all_tiles.key_missing++;
        ctx->all_tiles.num1_oor++;
        break;
    case OUTCOME_KEY_MISSING_NUM2_OOR:
        ctx->all_tiles.key_missing++;
        ctx->all_tiles.num2_oor++;
        break;
    case OUTCOME_KEY_MISSING_BOTH_OOR:
        ctx->all_tiles.key_missing++;
        ctx->all_tiles.both_oor++;
        break;
    case OUTCOME_DECODE_INVALID:
        ctx->all_tiles.decode_invalid++;
        break;
    }
    return 0;
}

static int cb_sec_file(const char *path, void *user)
{
    tilebits_census_ctx *ctx = (tilebits_census_ctx *)user;

    size_t len = 0;
    char err[256];
    void *buf = arc_vfs_read(ctx->v, path, &len, err, sizeof err);
    if (!buf) {
        ctx->sec_read_fail++;
        return 0;
    }

    arc_sec *s = NULL;
    int rc = arc_sec_parse((const uint8_t *)buf, len, arc_pro_default_wire, NULL, &s);
    if (rc != ARC_FMT_OK || !s) {
        ctx->sec_parse_fail++;
        if (s) { arc_sec_free(s); }
        free(buf);
        return 0;
    }

    if (!arc_sec_has_tiles(s)) {
        ctx->sectors_without_tiles++;
        arc_sec_free(s);
        free(buf);
        return 0;
    }

    ctx->total_sectors++;
    for (unsigned ty = 0; ty < ARC_SEC_SIDE; ty++) {
        for (unsigned tx = 0; tx < ARC_SEC_SIDE; tx++) {
            uint32_t tile = arc_sec_tile(s, tx, ty);
            if (process_tile(ctx, tile) != 0 || ctx->fatal_error) {
                arc_sec_free(s);
                free(buf);
                return 1;
            }
        }
    }

    arc_sec_free(s);
    free(buf);
    return 0;
}

int census_tilebits(arc_vfs *v)
{
    if (!v) {
        fprintf(stderr, "arcport-fmt: NULL VFS\n");
        return 1;
    }

    tilebits_census_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.v = v;
    for (int i = 0; i < 512; i++) {
        ctx.facade_num_frame_count[i] = -1;
    }
    frame_hist_init(&ctx.tile_frames_hist);

    if (u32_map_init(&ctx.tile_cache, 4096) != 0 ||
        path_set_init(&ctx.built_paths, 4096) != 0 ||
        path_set_init(&ctx.fallback_paths, 256) != 0 ||
        u32_map_init(&ctx.oor_tuples, 256) != 0 ||
        u32_map_init(&ctx.invalid_u32, 256) != 0 ||
        u32_map_init(&ctx.facade_cache, 1024) != 0 ||
        path_set_init(&ctx.facade_built_paths, 1024) != 0) {
        fprintf(stderr, "arcport-fmt: memory allocation failed\n");
        cleanup_census_ctx(&ctx);
        return 1;
    }

    /* 1. Load tilename.mes from VFS */
    size_t mes_len = 0;
    char err[256];
    void *mes_buf = arc_vfs_read(v, "art\\tile\\tilename.mes", &mes_len, err, sizeof err);
    if (!mes_buf) {
        mes_buf = arc_vfs_read(v, "art/tile/tilename.mes", &mes_len, err, sizeof err);
    }
    if (!mes_buf) {
        fprintf(stderr, "arcport-fmt: tile name table missing or unreadable\n");
        cleanup_census_ctx(&ctx);
        return 1;
    }

    int mes_err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_buf, mes_len, &mes_err);
    if (!mes) {
        fprintf(stderr, "arcport-fmt: tile name table parse failed\n");
        free(mes_buf);
        cleanup_census_ctx(&ctx);
        return 1;
    }

    int rc_table = arc_tile_table_init_from_mes(&ctx.table, mes);
    arc_mes_free(mes);
    free(mes_buf);
    if (rc_table != ARC_FMT_OK) {
        fprintf(stderr, "arcport-fmt: arc_tile_table_init_from_mes failed\n");
        cleanup_census_ctx(&ctx);
        return 1;
    }
    ctx.table_loaded = 1;

    /* 2. Load facadename.mes from VFS */
    size_t fmes_len = 0;
    void *fmes_buf = arc_vfs_read(v, "art\\facade\\facadename.mes", &fmes_len, err, sizeof err);
    if (!fmes_buf) {
        fmes_buf = arc_vfs_read(v, "art/facade/facadename.mes", &fmes_len, err, sizeof err);
    }
    if (!fmes_buf) {
        fprintf(stderr, "arcport-fmt: facade name table missing or unreadable\n");
        cleanup_census_ctx(&ctx);
        return 1;
    }

    int fmes_err = 0;
    arc_mes *fmes = arc_mes_parse((const uint8_t *)fmes_buf, fmes_len, &fmes_err);
    if (!fmes) {
        fprintf(stderr, "arcport-fmt: facade name table parse failed\n");
        free(fmes_buf);
        cleanup_census_ctx(&ctx);
        return 1;
    }

    int rc_ftable = arc_facade_table_init_from_mes(&ctx.facade_table, fmes);
    arc_mes_free(fmes);
    free(fmes_buf);
    if (rc_ftable != ARC_FMT_OK) {
        fprintf(stderr, "arcport-fmt: arc_facade_table_init_from_mes failed\n");
        cleanup_census_ctx(&ctx);
        return 1;
    }
    ctx.facade_table_loaded = 1;
    ctx.tables.tile_table = &ctx.table;
    ctx.tables.facade_table = &ctx.facade_table;

    /* 3. Enumerate all .sec files across all roots */
    if (arc_vfs_enumerate(v, "*.sec", cb_sec_file, &ctx) != 0 || ctx.fatal_error) {
        fprintf(stderr, "arcport-fmt: sector enumeration failed\n");
        cleanup_census_ctx(&ctx);
        return 1;
    }

    /* 4. Emit strictly aggregate-only metrics */
    printf("census tilebits: sectors total=%zu tiles_total=%llu\n",
           ctx.total_sectors, (unsigned long long)ctx.total_tiles);
    printf("census tilebits: sec_status sec_read_fail=%zu sec_parse_fail=%zu sectors_without_tiles=%zu\n",
           ctx.sec_read_fail, ctx.sec_parse_fail, ctx.sectors_without_tiles);

    /* Type nibble histogram */
    printf("census tilebits: type_nibble (nibble=count):");
    for (int i = 0; i < 16; i++) {
        if (ctx.type_nibble_hist[i] > 0) {
            printf(" (%d=%llu)", i, (unsigned long long)ctx.type_nibble_hist[i]);
        }
    }
    printf("\n");

    /* Invalid type nibble breakdown for nibble != 0 and nibble != 11 */
    for (int nib = 1; nib < 16; nib++) {
        if (nib == ARC_AID_TYPE_FACADE) { continue; }
        if (ctx.invalid_nibble_count[nib] > 0) {
            printf("census tilebits: invalid_nibble nibble=%d count=%llu bits:",
                   nib, (unsigned long long)ctx.invalid_nibble_count[nib]);
            for (int b = 0; b < 28; b++) {
                printf(" b%d=%llu", b, (unsigned long long)ctx.invalid_nibble_bits[nib][b]);
            }
            printf("\n");
        }
    }

    /* Per-field range statistics */
#define PRINT_FIELD_RANGE(field_name, hist, max_idx) do { \
        unsigned distinct = 0, min_val = (max_idx), max_val = 0; \
        int seen = 0; \
        for (unsigned idx = 0; idx <= (max_idx); idx++) { \
            if (hist[idx] > 0) { \
                distinct++; \
                if (!seen) { min_val = idx; seen = 1; } \
                max_val = idx; \
            } \
        } \
        if (!seen) { min_val = 0; max_val = 0; } \
        printf("census tilebits: field_ranges %s: min=%u max=%u distinct=%u\n", \
                (field_name), min_val, max_val, distinct); \
    } while (0)

    PRINT_FIELD_RANGE("num1", ctx.num1_hist, 63);
    PRINT_FIELD_RANGE("num2", ctx.num2_hist, 63);
    PRINT_FIELD_RANGE("raw_edge", ctx.raw_edge_hist, 15);
    PRINT_FIELD_RANGE("raw_frame", ctx.raw_frame_hist, 7);
    PRINT_FIELD_RANGE("tile_type", ctx.tile_type_hist, 1);
    PRINT_FIELD_RANGE("flippable1", ctx.flip1_hist, 1);
    PRINT_FIELD_RANGE("flippable2", ctx.flip2_hist, 1);
    PRINT_FIELD_RANGE("reserved_bits", ctx.reserved_hist, 31);
    PRINT_FIELD_RANGE("mirrored", ctx.mirrored_hist, 1);
#undef PRINT_FIELD_RANGE

    /* Per-field value-range histograms */
#define PRINT_FIELD_HIST(field_name, hist, max_idx) do { \
        printf("census tilebits: field_hist %s (val=count):", (field_name)); \
        for (unsigned idx = 0; idx <= (max_idx); idx++) { \
            if (hist[idx] > 0) { \
                printf(" (%u=%llu)", idx, (unsigned long long)hist[idx]); \
            } \
        } \
        printf("\n"); \
    } while (0)

    PRINT_FIELD_HIST("num1", ctx.num1_hist, 63);
    PRINT_FIELD_HIST("num2", ctx.num2_hist, 63);
    PRINT_FIELD_HIST("raw_edge", ctx.raw_edge_hist, 15);
    PRINT_FIELD_HIST("raw_frame", ctx.raw_frame_hist, 7);
    PRINT_FIELD_HIST("tile_type", ctx.tile_type_hist, 1);
    PRINT_FIELD_HIST("flippable1", ctx.flip1_hist, 1);
    PRINT_FIELD_HIST("flippable2", ctx.flip2_hist, 1);
    PRINT_FIELD_HIST("reserved_bits", ctx.reserved_hist, 31);
    PRINT_FIELD_HIST("mirrored", ctx.mirrored_hist, 1);
#undef PRINT_FIELD_HIST

    /* Tile name table size */
    size_t table_total = ctx.table.outdoor_flippable_count +
                         ctx.table.outdoor_nonflippable_count +
                         ctx.table.indoor_flippable_count +
                         ctx.table.indoor_nonflippable_count;
    printf("census tilebits: table size=%zu outdoor_flip=%zu outdoor_nonflip=%zu indoor_flip=%zu indoor_nonflip=%zu\n",
           table_total,
           (size_t)ctx.table.outdoor_flippable_count,
           (size_t)ctx.table.outdoor_nonflippable_count,
           (size_t)ctx.table.indoor_flippable_count,
           (size_t)ctx.table.indoor_nonflippable_count);

    /* Distinct keys */
    size_t distinct_total = ctx.distinct_keys.key_ok +
                            ctx.distinct_keys.key_missing +
                            ctx.distinct_keys.decode_invalid;
    printf("census tilebits: keys_distinct total=%zu key_ok=%zu key_missing=%zu decode_invalid=%zu\n",
           distinct_total,
           ctx.distinct_keys.key_ok,
           ctx.distinct_keys.key_missing,
           ctx.distinct_keys.decode_invalid);

    /* All tiles */
    printf("census tilebits: keys_all_tiles total=%llu key_ok=%llu key_missing=%llu decode_invalid=%llu\n",
           (unsigned long long)ctx.all_tiles.total,
           (unsigned long long)ctx.all_tiles.key_ok,
           (unsigned long long)ctx.all_tiles.key_missing,
           (unsigned long long)ctx.all_tiles.decode_invalid);

    /* Key missing breakdown (distinct) */
    printf("census tilebits: key_missing_distinct num1_oor=%zu num2_oor=%zu both_oor=%zu art_missing=%zu\n",
           ctx.distinct_keys.num1_oor,
           ctx.distinct_keys.num2_oor,
           ctx.distinct_keys.both_oor,
           ctx.distinct_keys.art_missing);

    /* Key missing breakdown (all tiles) */
    printf("census tilebits: key_missing_all_tiles num1_oor=%llu num2_oor=%llu both_oor=%llu art_missing=%llu\n",
           (unsigned long long)ctx.all_tiles.num1_oor,
           (unsigned long long)ctx.all_tiles.num2_oor,
           (unsigned long long)ctx.all_tiles.both_oor,
           (unsigned long long)ctx.all_tiles.art_missing);

    /* ART reader parse check */
    printf("census tilebits: art_parse distinct_existing=%zu art_parse_ok=%zu art_parse_fail=%zu\n",
           ctx.distinct_keys.key_ok,
           ctx.art_parse_ok,
           ctx.art_parse_fail);
    printf("census tilebits: tile_art_frames (frames=count):");
    for (size_t i = 0; i < ctx.tile_frames_hist.count; i++) {
        printf(" (%u=%zu)", ctx.tile_frames_hist.entries[i].frames, ctx.tile_frames_hist.entries[i].count);
    }
    printf("\n");

    /* Facade table size */
    printf("census tilebits: facade_table size=%zu\n", ctx.facade_table.count);

    /* Facade fields range and histograms */
    printf("census tilebits: facade_fields number_distinct=%u number_min=%u number_max=%u frame_min=%u frame_max=%u tile_type_indoor=%llu tile_type_outdoor=%llu\n",
           ctx.facade_number_distinct,
           ctx.facade_number_min,
           ctx.facade_number_max,
           ctx.facade_frame_min,
           ctx.facade_frame_max,
           (unsigned long long)ctx.facade_tile_type_indoor,
           (unsigned long long)ctx.facade_tile_type_outdoor);
    printf("census tilebits: facade_field_hist tile_type (val=count): (0=%llu) (1=%llu)\n",
           (unsigned long long)ctx.facade_tile_type_indoor,
           (unsigned long long)ctx.facade_tile_type_outdoor);

    /* Facade distinct words and keys */
    printf("census tilebits: facade_words_distinct total=%zu ok=%zu missing=%zu\n",
           ctx.facade_words_distinct.total,
           ctx.facade_words_distinct.ok,
           ctx.facade_words_distinct.missing);
    printf("census tilebits: facade_keys_distinct total=%zu key_ok=%zu key_missing=%zu\n",
           ctx.facade_keys_distinct.total,
           ctx.facade_keys_distinct.key_ok,
           ctx.facade_keys_distinct.key_missing);
    printf("census tilebits: facade_keys_all_tiles total=%llu key_ok=%llu key_missing=%llu\n",
           (unsigned long long)ctx.facade_all_tiles.total,
           (unsigned long long)ctx.facade_all_tiles.key_ok,
           (unsigned long long)ctx.facade_all_tiles.key_missing);

    /* Facade ART parse */
    printf("census tilebits: facade_art_parse distinct_existing=%zu art_parse_ok=%zu art_parse_fail=%zu\n",
           ctx.facade_keys_distinct.key_ok,
           ctx.facade_art_parse_ok,
           ctx.facade_art_parse_fail);
    printf("census tilebits: facade_art_frames frame_count_min=%u frame_count_max=%u frame_ok=%zu frame_oob=%zu\n",
           ctx.facade_art_frame_count_min,
           ctx.facade_art_frame_count_max,
           ctx.facade_words_frame_ok,
           ctx.facade_words_frame_oob);

    /* Type 0 missing reason classes and edge histogram */
    printf("census tilebits: type0_missing_classes transition=%zu solid=%zu indoor=%zu mirrored=%zu not_mirrored=%zu\n",
           ctx.type0_missing_classes.transition,
           ctx.type0_missing_classes.solid,
           ctx.type0_missing_classes.indoor,
           ctx.type0_missing_classes.mirrored,
           ctx.type0_missing_classes.not_mirrored);

    printf("census tilebits: type0_missing_edges (edge=count):");
    for (int e = 0; e < 16; e++) {
        if (ctx.type0_missing_edges[e] > 0) {
            printf(" (%d=%zu)", e, ctx.type0_missing_edges[e]);
        }
    }
    printf("\n");

    /* Type 0 fallback resolution */
    printf("census tilebits: type0_fallback_resolved distinct_alternate=%zu distinct_inverse=%zu distinct_base=%zu distinct_total=%zu tiles_alternate=%llu tiles_inverse=%llu tiles_base=%llu tiles_total=%llu\n",
           ctx.fallback.distinct_alternate,
           ctx.fallback.distinct_inverse,
           ctx.fallback.distinct_base,
           ctx.fallback.distinct_total,
           (unsigned long long)ctx.fallback.tiles_alternate,
           (unsigned long long)ctx.fallback.tiles_inverse,
           (unsigned long long)ctx.fallback.tiles_base,
           (unsigned long long)ctx.fallback.tiles_total);
    printf("census tilebits: distinct_paths primary=%zu fallback=%zu\n",
           ctx.built_paths.count,
           ctx.fallback_paths.count);

    /* Final line across both types */
    uint64_t all_total = ctx.total_tiles;
    uint64_t all_ok = ctx.all_tiles.key_ok + ctx.fallback.tiles_total + ctx.facade_all_tiles.key_ok;
    uint64_t all_missing = (all_total >= all_ok) ? (all_total - all_ok) : 0;
    printf("census tilebits: resolved_all_tiles total=%llu ok=%llu missing=%llu\n",
           (unsigned long long)all_total,
           (unsigned long long)all_ok,
           (unsigned long long)all_missing);

    cleanup_census_ctx(&ctx);

    if (ctx.sec_read_fail > 0 || ctx.sec_parse_fail > 0) {
        fprintf(stderr, "arcport-fmt: sector read or parse failures encountered\n");
        return 1;
    }
    return 0;
}
