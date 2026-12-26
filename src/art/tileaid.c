/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tile ArtID and Facade ArtID decoding and art key resolution (B-097, B-098, D-109, D-111).
 *
 * References:
 *   ArcNET (MIT, Bia10/ArcNET):
 *     - src/Core/ArcNET.Core/Primitives/ArtId.cs
 *     - src/Editor/ArcNET.Editor/EditorWorkspace.cs
 *     - src/GameData/ArcNET.GameData.Workspace/WorkspaceTileArtCatalogBuilder.cs
 *     - src/Editor/ArcNET.Editor/EditorMapFacadePaintableSceneBuilder.cs
 *     - src/Formats/ArcNET.Formats/FacWalkFormat.cs
 *
 * Implemented in clean-room C without copying verbatim code.
 */
#include "art/tileaid.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ArcNET s_tileEdgeCodes (EditorWorkspace.cs line 64):
 *   ['0', '6', 'b', '4', '8', '9', '2', '3', '7', 'e', 'a', '5', 'd', 'c', '1', '0']
 * Maps edge index 0..15 to canonical filename character [UNVERIFIED]. */
static const char s_tile_edge_codes[16] = {
    '0', '6', 'b', '4', '8', '9', '2', '3',
    '7', 'e', 'a', '5', 'd', 'c', '1', '0'
};

/* ArcNET s_tileEdgeDecodeWhenFlagsSet (EditorWorkspace.cs line 84):
 * Maps raw_edge (0..15) to effective edge when mirrored flag is set [UNVERIFIED]. */
static const uint8_t s_tile_edge_mirrored[16] = {
    0, 1, 2, 9, 4, 5, 12, 13, 2, 9, 10, 11, 12, 13, 14, 15
};

/* ArcNET s_tileEdgeDecodeWhenFlagsClear (EditorWorkspace.cs line 83):
 * Alternate edge decoding table used when mirrored flag is clear or in alternate table mode [UNVERIFIED]. */
static const uint8_t s_tile_edge_alternate_clear[16] = {
    0, 1, 8, 3, 4, 5, 6, 7, 8, 3, 10, 11, 6, 7, 14, 15
};

static int tile_strcasecmp(const char *a, const char *b)
{
    if (!a || !b) { return (a == b) ? 0 : (a ? 1 : -1); }
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) { return ca - cb; }
        a++;
        b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int arc_tile_aid_decode(uint32_t raw, arc_tile_aid *out)
{
    if (!out) { return ARC_FMT_EINVAL; }

    out->raw           = raw;
    out->art_type      = (uint8_t)((raw >> ARC_TILE_AID_TYPE_SHIFT) & ARC_TILE_AID_TYPE_MASK);
    out->num1          = (uint8_t)((raw >> ARC_TILE_AID_NUM1_SHIFT) & ARC_TILE_AID_NUM1_MASK);
    out->num2          = (uint8_t)((raw >> ARC_TILE_AID_NUM2_SHIFT) & ARC_TILE_AID_NUM2_MASK);
    out->raw_edge      = (uint8_t)((raw >> ARC_TILE_AID_RAW_EDGE_SHIFT) & ARC_TILE_AID_RAW_EDGE_MASK);
    out->raw_frame     = (uint8_t)((raw >> ARC_TILE_AID_RAW_FRAME_SHIFT) & ARC_TILE_AID_RAW_FRAME_MASK);
    out->tile_type     = (uint8_t)((raw >> ARC_TILE_AID_TILE_TYPE_SHIFT) & ARC_TILE_AID_TILE_TYPE_MASK);
    out->flippable1    = (uint8_t)((raw >> ARC_TILE_AID_FLIP1_SHIFT) & ARC_TILE_AID_FLIP1_MASK);
    out->flippable2    = (uint8_t)((raw >> ARC_TILE_AID_FLIP2_SHIFT) & ARC_TILE_AID_FLIP2_MASK);
    out->reserved_bits = (uint8_t)((raw >> ARC_TILE_AID_RESERVED_SHIFT) & ARC_TILE_AID_RESERVED_MASK);
    out->mirrored      = (uint8_t)((raw >> ARC_TILE_AID_MIRRORED_SHIFT) & ARC_TILE_AID_MIRRORED_MASK);

    if (out->art_type != ARC_AID_TYPE_TILE) {
        return ARC_FMT_ERANGE;
    }
    return ARC_FMT_OK;
}

int arc_tile_aid_is_valid(const arc_tile_aid *aid)
{
    if (!aid) { return 0; }
    if (aid->art_type != ARC_AID_TYPE_TILE) { return 0; }
    if (aid->num1 > ARC_TILE_MAX_NUM) { return 0; }
    if (aid->num2 > ARC_TILE_MAX_NUM) { return 0; }
    if (aid->raw_edge > ARC_TILE_MAX_EDGE) { return 0; }
    if (aid->raw_frame > ARC_TILE_MAX_FRAME) { return 0; }
    if (aid->tile_type > 1) { return 0; }
    if (aid->flippable1 > 1) { return 0; }
    if (aid->flippable2 > 1) { return 0; }
    if (aid->reserved_bits > 31) { return 0; }
    if (aid->mirrored > 1) { return 0; }
    return 1;
}

int arc_tile_aid_encode(const arc_tile_aid *aid, uint32_t *raw_out)
{
    if (!aid || !raw_out) { return ARC_FMT_EINVAL; }
    if (!arc_tile_aid_is_valid(aid)) { return ARC_FMT_ERANGE; }

    *raw_out = ((uint32_t)aid->art_type << ARC_TILE_AID_TYPE_SHIFT) |
               ((uint32_t)aid->num1 << ARC_TILE_AID_NUM1_SHIFT) |
               ((uint32_t)aid->num2 << ARC_TILE_AID_NUM2_SHIFT) |
               ((uint32_t)aid->raw_edge << ARC_TILE_AID_RAW_EDGE_SHIFT) |
               ((uint32_t)aid->raw_frame << ARC_TILE_AID_RAW_FRAME_SHIFT) |
               ((uint32_t)aid->tile_type << ARC_TILE_AID_TILE_TYPE_SHIFT) |
               ((uint32_t)aid->flippable1 << ARC_TILE_AID_FLIP1_SHIFT) |
               ((uint32_t)aid->flippable2 << ARC_TILE_AID_FLIP2_SHIFT) |
               ((uint32_t)aid->reserved_bits << ARC_TILE_AID_RESERVED_SHIFT) |
               ((uint32_t)aid->mirrored << ARC_TILE_AID_MIRRORED_SHIFT);
    return ARC_FMT_OK;
}

uint8_t arc_tile_aid_decoded_edge_ex(const arc_tile_aid *aid, int use_alternate)
{
    if (!aid) { return 0; }
    uint8_t raw = aid->raw_edge & ARC_TILE_MAX_EDGE;
    if (use_alternate) {
        return aid->mirrored ? s_tile_edge_alternate_clear[raw] : s_tile_edge_mirrored[raw];
    }
    return aid->mirrored ? s_tile_edge_mirrored[raw] : raw;
}

uint8_t arc_tile_aid_decoded_edge(const arc_tile_aid *aid)
{
    return arc_tile_aid_decoded_edge_ex(aid, 0);
}

uint8_t arc_tile_aid_decoded_frame(const arc_tile_aid *aid)
{
    if (!aid) { return 0; }
    return aid->raw_frame & ARC_TILE_MAX_FRAME;
}

int arc_tile_aid_build_key_ex(const arc_tile_aid *aid,
                              arc_tile_name_lookup_fn lookup,
                              void *user,
                              int use_alternate_edge,
                              arc_tile_key_branch *branch_out,
                              char *buf,
                              size_t cap)
{
    if (!aid || !lookup || !buf || cap == 0) {
        return ARC_FMT_EINVAL;
    }
    if (!arc_tile_aid_is_valid(aid)) {
        return ARC_FMT_ERANGE;
    }

    arc_tile_name_info info1 = {0};
    int rc = lookup(user, aid->tile_type, aid->flippable1, aid->num1, &info1);
    if (rc != ARC_FMT_OK) { return rc; }
    if (!info1.name || !info1.name[0]) { return ARC_FMT_ENOENT; }

    arc_tile_name_info info2 = {0};
    rc = lookup(user, aid->tile_type, aid->flippable2, aid->num2, &info2);
    if (rc != ARC_FMT_OK) { return rc; }
    if (!info2.name || !info2.name[0]) { return ARC_FMT_ENOENT; }

    uint8_t edge = arc_tile_aid_decoded_edge_ex(aid, use_alternate_edge);
    uint8_t frame = arc_tile_aid_decoded_frame(aid);
    char edge_code = s_tile_edge_codes[edge];
    char frame_code = (char)('a' + frame);

    arc_tile_key_branch branch = ARC_TILE_KEY_BRANCH_UNKNOWN;
    int n = 0;
    if (edge == 15) {
        /* Solid ground tile by edge 15 */
        branch = (aid->tile_type == 0) ? ARC_TILE_KEY_BRANCH_INDOOR_BASE : ARC_TILE_KEY_BRANCH_SOLID_EDGE15;
        n = snprintf(buf, cap, "art\\tile\\%sbse%c%c.art", info1.name, edge_code, frame_code);
    } else if (tile_strcasecmp(info1.name, info2.name) == 0) {
        /* Solid ground tile by stem equality */
        branch = (aid->tile_type == 0) ? ARC_TILE_KEY_BRANCH_INDOOR_BASE : ARC_TILE_KEY_BRANCH_SOLID_SAME_STEM;
        n = snprintf(buf, cap, "art\\tile\\%sbse%c%c.art", info1.name, edge_code, frame_code);
    } else if (edge == 0) {
        /* Base terrain transition from secondary (ArcNET) */
        branch = (aid->tile_type == 0) ? ARC_TILE_KEY_BRANCH_INDOOR_BASE : ARC_TILE_KEY_BRANCH_SOLID_EDGE0;
        n = snprintf(buf, cap, "art\\tile\\%sbse%c%c.art", info2.name, s_tile_edge_codes[0], frame_code);
    } else if (info1.order < 0) {
        /* Name 1 not in outdoor order table (e.g. indoor composite tile) */
        branch = ARC_TILE_KEY_BRANCH_INDOOR_BASE;
        n = snprintf(buf, cap, "art\\tile\\%sbse%c%c.art", info1.name, edge_code, frame_code);
    } else if (info2.order < 0) {
        /* Name 2 not in outdoor order table */
        branch = ARC_TILE_KEY_BRANCH_INDOOR_BASE;
        n = snprintf(buf, cap, "art\\tile\\%sbse%c%c.art", info2.name, s_tile_edge_codes[15 - edge], frame_code);
    } else if (info1.order < info2.order) {
        /* Standard outdoor transition: lower order first */
        branch = ARC_TILE_KEY_BRANCH_TRANSITION;
        n = snprintf(buf, cap, "art\\tile\\%s%s%c%c.art", info1.name, info2.name, edge_code, frame_code);
    } else {
        /* Reversed outdoor transition: higher order inverted */
        branch = ARC_TILE_KEY_BRANCH_INVERSE_TRANSITION;
        n = snprintf(buf, cap, "art\\tile\\%s%s%c%c.art", info2.name, info1.name, s_tile_edge_codes[15 - edge], frame_code);
    }

    if (n < 0 || (size_t)n >= cap) {
        return ARC_FMT_EINVAL;
    }
    if (branch_out) {
        *branch_out = branch;
    }
    return ARC_FMT_OK;
}

int arc_tile_aid_build_key(const arc_tile_aid *aid,
                           arc_tile_name_lookup_fn lookup,
                           void *user,
                           char *buf,
                           size_t cap)
{
    return arc_tile_aid_build_key_ex(aid, lookup, user, 0, NULL, buf, cap);
}

int arc_tile_build_key_from_raw(uint32_t raw,
                                arc_tile_name_lookup_fn lookup,
                                void *user,
                                char *buf,
                                size_t cap)
{
    arc_tile_aid aid;
    int rc = arc_tile_aid_decode(raw, &aid);
    if (rc != ARC_FMT_OK) { return rc; }
    return arc_tile_aid_build_key(&aid, lookup, user, buf, cap);
}

int arc_tile_aid_build_fallback_key(const arc_tile_aid *aid,
                                    arc_tile_name_lookup_fn lookup,
                                    void *user,
                                    arc_tile_fallback_mode mode,
                                    char *buf,
                                    size_t cap)
{
    if (!aid || !lookup || !buf || cap == 0) {
        return ARC_FMT_EINVAL;
    }
    if (!arc_tile_aid_is_valid(aid)) {
        return ARC_FMT_ERANGE;
    }

    /* Build primary key first to ensure fallback produces a distinct alternative */
    char primary[ARC_TILE_PATH_MAX_LEN];
    int rc = arc_tile_aid_build_key(aid, lookup, user, primary, sizeof primary);
    if (rc != ARC_FMT_OK) { return rc; }

    arc_tile_name_info info1 = {0};
    rc = lookup(user, aid->tile_type, aid->flippable1, aid->num1, &info1);
    if (rc != ARC_FMT_OK || !info1.name || !info1.name[0]) { return ARC_FMT_ENOENT; }

    arc_tile_name_info info2 = {0};
    rc = lookup(user, aid->tile_type, aid->flippable2, aid->num2, &info2);
    if (rc != ARC_FMT_OK || !info2.name || !info2.name[0]) { return ARC_FMT_ENOENT; }

    uint8_t edge = arc_tile_aid_decoded_edge(aid);
    uint8_t frame = arc_tile_aid_decoded_frame(aid);
    char edge_code = s_tile_edge_codes[edge];
    char frame_code = (char)('a' + frame);

    int n = 0;
    switch (mode) {
    case ARC_TILE_FALLBACK_ALTERNATE_EDGE:
        rc = arc_tile_aid_build_key_ex(aid, lookup, user, 1, NULL, buf, cap);
        if (rc != ARC_FMT_OK) { return rc; }
        if (tile_strcasecmp(buf, primary) == 0) {
            return ARC_FMT_ENOENT;
        }
        return ARC_FMT_OK;

    case ARC_TILE_FALLBACK_INVERSE_PAIR:
        /* Only valid for outdoor transitions with both orders known and distinct names */
        if (edge == 15 || edge == 0 || tile_strcasecmp(info1.name, info2.name) == 0 ||
            info1.order < 0 || info2.order < 0) {
            return ARC_FMT_ENOENT;
        }
        if (info1.order < info2.order) {
            /* Primary was info1+info2 with edge_code; inverse is info2+info1 with 15-edge */
            n = snprintf(buf, cap, "art\\tile\\%s%s%c%c.art",
                         info2.name, info1.name, s_tile_edge_codes[15 - edge], frame_code);
        } else {
            /* Primary was info2+info1 with 15-edge; inverse is info1+info2 with edge_code */
            n = snprintf(buf, cap, "art\\tile\\%s%s%c%c.art",
                         info1.name, info2.name, edge_code, frame_code);
        }
        break;

    case ARC_TILE_FALLBACK_BASE_NAME1:
        n = snprintf(buf, cap, "art\\tile\\%sbse%c%c.art", info1.name, edge_code, frame_code);
        break;

    case ARC_TILE_FALLBACK_BASE_NAME2:
        n = snprintf(buf, cap, "art\\tile\\%sbse%c%c.art", info2.name, s_tile_edge_codes[0], frame_code);
        break;

    default:
        return ARC_FMT_EINVAL;
    }

    if (n < 0 || (size_t)n >= cap) {
        return ARC_FMT_EINVAL;
    }
    if (tile_strcasecmp(buf, primary) == 0) {
        return ARC_FMT_ENOENT;
    }
    return ARC_FMT_OK;
}

int arc_tile_build_fallback_key_from_raw(uint32_t raw,
                                         arc_tile_name_lookup_fn lookup,
                                         void *user,
                                         arc_tile_fallback_mode mode,
                                         char *buf,
                                         size_t cap)
{
    arc_tile_aid aid;
    int rc = arc_tile_aid_decode(raw, &aid);
    if (rc != ARC_FMT_OK) { return rc; }
    return arc_tile_aid_build_fallback_key(&aid, lookup, user, mode, buf, cap);
}

/* Helper for sorting MES entries by index then file order */
/* Bounded name copy (GCC 14 -Wstringop-truncation-safe strncpy replacement):
 * copies at most cap-1 bytes and always NUL-terminates. */
static void copy_bounded_name(char *dst, const char *src, size_t cap)
{
    const char *nul = memchr(src, '\0', cap - 1);
    size_t n = nul ? (size_t)(nul - src) : cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int cmp_mes_entries(const void *a, const void *b)
{
    const arc_mes_entry *ea = *(const arc_mes_entry *const *)a;
    const arc_mes_entry *eb = *(const arc_mes_entry *const *)b;
    if (ea->index != eb->index) {
        return (ea->index < eb->index) ? -1 : 1;
    }
    return (ea->order < eb->order) ? -1 : (ea->order > eb->order ? 1 : 0);
}

static int normalize_tile_name(const char *text, size_t text_len, char *out, size_t out_cap)
{
    if (!text || text_len == 0 || !out || out_cap == 0) { return 0; }

    /* Skip leading whitespace */
    size_t i = 0;
    while (i < text_len && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) {
        i++;
    }
    if (i >= text_len) { return 0; }

    /* Stop at first '/', whitespace, or end of string */
    size_t start = i;
    while (i < text_len && text[i] != '/' && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n') {
        i++;
    }
    size_t tok_len = i - start;
    if (tok_len == 0 || tok_len >= out_cap) { return 0; }

    memcpy(out, text + start, tok_len);
    out[tok_len] = '\0';
    return 1;
}

int arc_tile_table_init_from_mes(arc_tile_table *table, const arc_mes *mes)
{
    if (!table || !mes) { return ARC_FMT_EINVAL; }
    memset(table, 0, sizeof(*table));

    size_t count = arc_mes_count(mes);
    if (count == 0) { return ARC_FMT_OK; }

    const arc_mes_entry **entries = (const arc_mes_entry **)malloc(count * sizeof(*entries));
    if (!entries) { return ARC_FMT_ENOMEM; }

    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        const arc_mes_entry *e = arc_mes_at(mes, i);
        if (e && e->index >= 0 && e->index < 400) {
            entries[n++] = e;
        }
    }

    if (n > 1) {
        qsort(entries, n, sizeof(*entries), cmp_mes_entries);
    }

    for (size_t i = 0; i < n; i++) {
        const arc_mes_entry *e = entries[i];
        char name[ARC_TILE_NAME_MAX_LEN];
        if (!normalize_tile_name(e->text, e->text_len, name, sizeof name)) {
            continue;
        }

        if (e->index < 100) {
            if (table->outdoor_flippable_count < ARC_TILE_TABLE_MAX_ENTRIES) {
                uint8_t idx = table->outdoor_flippable_count++;
                copy_bounded_name(table->outdoor_flippable[idx].name, name, ARC_TILE_NAME_MAX_LEN);
                table->outdoor_flippable[idx].order = -1;
            }
        } else if (e->index < 200) {
            if (table->outdoor_nonflippable_count < ARC_TILE_TABLE_MAX_ENTRIES) {
                uint8_t idx = table->outdoor_nonflippable_count++;
                copy_bounded_name(table->outdoor_nonflippable[idx].name, name, ARC_TILE_NAME_MAX_LEN);
                table->outdoor_nonflippable[idx].order = -1;
            }
        } else if (e->index < 300) {
            if (table->indoor_flippable_count < ARC_TILE_TABLE_MAX_ENTRIES) {
                uint8_t idx = table->indoor_flippable_count++;
                copy_bounded_name(table->indoor_flippable[idx].name, name, ARC_TILE_NAME_MAX_LEN);
                table->indoor_flippable[idx].order = -1;
            }
        } else if (e->index < 400) {
            if (table->indoor_nonflippable_count < ARC_TILE_TABLE_MAX_ENTRIES) {
                uint8_t idx = table->indoor_nonflippable_count++;
                copy_bounded_name(table->indoor_nonflippable[idx].name, name, ARC_TILE_NAME_MAX_LEN);
                table->indoor_nonflippable[idx].order = -1;
            }
        }
    }

    free(entries);

    /* Compute orders for outdoor tile names matching ArcNET OrderByName logic:
     *   outdoor_flippable names get order = first entryIndex seen (0, 1, 2, ...)
     *   outdoor_nonflippable names get order = outdoor_flippable_count + entryIndex */
    for (uint8_t i = 0; i < table->outdoor_flippable_count; i++) {
        int existing_order = -1;
        for (uint8_t k = 0; k < i; k++) {
            if (tile_strcasecmp(table->outdoor_flippable[k].name, table->outdoor_flippable[i].name) == 0) {
                existing_order = table->outdoor_flippable[k].order;
                break;
            }
        }
        table->outdoor_flippable[i].order = (existing_order >= 0) ? existing_order : (int)i;
    }

    for (uint8_t j = 0; j < table->outdoor_nonflippable_count; j++) {
        int existing_order = -1;
        for (uint8_t k = 0; k < table->outdoor_flippable_count; k++) {
            if (tile_strcasecmp(table->outdoor_flippable[k].name, table->outdoor_nonflippable[j].name) == 0) {
                existing_order = table->outdoor_flippable[k].order;
                break;
            }
        }
        if (existing_order < 0) {
            for (uint8_t k = 0; k < j; k++) {
                if (tile_strcasecmp(table->outdoor_nonflippable[k].name, table->outdoor_nonflippable[j].name) == 0) {
                    existing_order = table->outdoor_nonflippable[k].order;
                    break;
                }
            }
        }
        table->outdoor_nonflippable[j].order = (existing_order >= 0) ? existing_order : ((int)table->outdoor_flippable_count + (int)j);
    }

    /* Indoor tiles have order = -1 (unordered / single-base format) */
    return ARC_FMT_OK;
}

int arc_tile_table_lookup(void *user,
                          uint8_t tile_type,
                          uint8_t flippable,
                          uint8_t num,
                          arc_tile_name_info *out)
{
    if (!user || !out) { return ARC_FMT_EINVAL; }
    if (num > ARC_TILE_MAX_NUM) { return ARC_FMT_ENOENT; }
    const arc_tile_table *table = (const arc_tile_table *)user;

    if (tile_type != 0) {
        /* Outdoor */
        if (flippable != 0) {
            if (num >= table->outdoor_flippable_count) { return ARC_FMT_ENOENT; }
            out->name  = table->outdoor_flippable[num].name;
            out->order = table->outdoor_flippable[num].order;
            return ARC_FMT_OK;
        } else {
            if (num >= table->outdoor_nonflippable_count) { return ARC_FMT_ENOENT; }
            out->name  = table->outdoor_nonflippable[num].name;
            out->order = table->outdoor_nonflippable[num].order;
            return ARC_FMT_OK;
        }
    } else {
        /* Indoor */
        if (flippable != 0) {
            if (num >= table->indoor_flippable_count) { return ARC_FMT_ENOENT; }
            out->name  = table->indoor_flippable[num].name;
            out->order = -1;
            return ARC_FMT_OK;
        } else {
            if (num >= table->indoor_nonflippable_count) { return ARC_FMT_ENOENT; }
            out->name  = table->indoor_nonflippable[num].name;
            out->order = -1;
            return ARC_FMT_OK;
        }
    }
}

/* ---- Facade ArtID operations (B-098 / D-111) ------------------------------ */

int arc_facade_aid_decode(uint32_t raw, arc_facade_aid *out)
{
    if (!out) { return ARC_FMT_EINVAL; }

    out->raw           = raw;
    out->art_type      = (uint8_t)((raw >> ARC_FACADE_AID_TYPE_SHIFT) & ARC_FACADE_AID_TYPE_MASK);
    out->facade_number = (uint16_t)(((raw >> ARC_FACADE_AID_NUM_LOW_SHIFT) & ARC_FACADE_AID_NUM_LOW_MASK) |
                                    (((raw >> ARC_FACADE_AID_NUM_HIGH_SHIFT) & ARC_FACADE_AID_NUM_HIGH_MASK) << 8));
    out->frame         = (uint16_t)((raw >> ARC_FACADE_AID_FRAME_SHIFT) & ARC_FACADE_AID_FRAME_MASK);
    out->tile_type     = (uint8_t)((raw >> ARC_FACADE_AID_TILE_TYPE_SHIFT) & ARC_FACADE_AID_TILE_TYPE_MASK);
    out->walkable      = (uint8_t)((raw >> ARC_FACADE_AID_WALKABLE_SHIFT) & ARC_FACADE_AID_WALKABLE_MASK);
    out->tag           = (uint8_t)((raw >> ARC_FACADE_AID_TAG_SHIFT) & ARC_FACADE_AID_TAG_MASK);
    out->bit26         = (uint8_t)((raw >> ARC_FACADE_AID_BIT26_SHIFT) & ARC_FACADE_AID_BIT26_MASK);

    if (out->art_type != ARC_AID_TYPE_FACADE) {
        return ARC_FMT_ERANGE;
    }
    return ARC_FMT_OK;
}

int arc_facade_aid_is_valid(const arc_facade_aid *aid)
{
    if (!aid) { return 0; }
    if (aid->art_type != ARC_AID_TYPE_FACADE) { return 0; }
    if (aid->facade_number > ARC_FACADE_MAX_NUMBER) { return 0; }
    if (aid->frame > ARC_FACADE_MAX_FRAME) { return 0; }
    if (aid->tile_type > 1) { return 0; }
    if (aid->walkable > 1) { return 0; }
    if (aid->tag > 63) { return 0; }
    if (aid->bit26 > 1) { return 0; }
    return 1;
}

int arc_facade_aid_encode(const arc_facade_aid *aid, uint32_t *raw_out)
{
    if (!aid || !raw_out) { return ARC_FMT_EINVAL; }
    if (!arc_facade_aid_is_valid(aid)) { return ARC_FMT_ERANGE; }

    *raw_out = ((uint32_t)(aid->art_type & ARC_FACADE_AID_TYPE_MASK) << ARC_FACADE_AID_TYPE_SHIFT) |
               (((uint32_t)aid->facade_number & 0x100u) << (ARC_FACADE_AID_NUM_HIGH_SHIFT - 8)) |
               ((uint32_t)(aid->bit26 & ARC_FACADE_AID_BIT26_MASK) << ARC_FACADE_AID_BIT26_SHIFT) |
               ((uint32_t)(aid->tile_type & ARC_FACADE_AID_TILE_TYPE_MASK) << ARC_FACADE_AID_TILE_TYPE_SHIFT) |
               (((uint32_t)aid->facade_number & ARC_FACADE_AID_NUM_LOW_MASK) << ARC_FACADE_AID_NUM_LOW_SHIFT) |
               ((uint32_t)(aid->tag & ARC_FACADE_AID_TAG_MASK) << ARC_FACADE_AID_TAG_SHIFT) |
               ((uint32_t)(aid->frame & ARC_FACADE_AID_FRAME_MASK) << ARC_FACADE_AID_FRAME_SHIFT) |
               ((uint32_t)(aid->walkable & ARC_FACADE_AID_WALKABLE_MASK) << ARC_FACADE_AID_WALKABLE_SHIFT);
    return ARC_FMT_OK;
}

static int normalize_facade_name(const char *text, size_t text_len, char *out, size_t out_cap)
{
    if (!text || text_len == 0 || !out || out_cap == 0) { return 0; }

    /* Skip leading whitespace */
    size_t start = 0;
    while (start < text_len && (text[start] == ' ' || text[start] == '\t' ||
                                text[start] == '\r' || text[start] == '\n')) {
        start++;
    }
    if (start >= text_len) { return 0; }

    /* Trim trailing whitespace and newlines */
    size_t end = text_len;
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' ||
                           text[end - 1] == '\r' || text[end - 1] == '\n')) {
        end--;
    }
    size_t tok_len = end - start;
    if (tok_len == 0) { return 0; }

    /* Strip trailing .art (case-insensitive) if present */
    if (tok_len >= 4) {
        const char *tail = text + start + tok_len - 4;
        if (tail[0] == '.' &&
            (tail[1] == 'a' || tail[1] == 'A') &&
            (tail[2] == 'r' || tail[2] == 'R') &&
            (tail[3] == 't' || tail[3] == 'T')) {
            tok_len -= 4;
            while (tok_len > 0 && (text[start + tok_len - 1] == ' ' || text[start + tok_len - 1] == '\t')) {
                tok_len--;
            }
        }
    }
    if (tok_len == 0 || tok_len >= out_cap) { return 0; }

    memcpy(out, text + start, tok_len);
    out[tok_len] = '\0';
    return 1;
}

int arc_facade_table_init_from_mes(arc_facade_table *table, const arc_mes *mes)
{
    if (!table || !mes) { return ARC_FMT_EINVAL; }
    memset(table, 0, sizeof(*table));

    size_t count = arc_mes_count(mes);
    for (size_t i = 0; i < count; i++) {
        const arc_mes_entry *e = arc_mes_at(mes, i);
        if (!e || e->index < 0 || e->index >= ARC_FACADE_TABLE_MAX_ENTRIES) {
            continue;
        }
        if (table->present[e->index]) {
            continue; /* first entry for index wins */
        }
        char name[ARC_FACADE_NAME_MAX_LEN];
        if (!normalize_facade_name(e->text, e->text_len, name, sizeof name)) {
            continue;
        }
        copy_bounded_name(table->names[e->index], name, ARC_FACADE_NAME_MAX_LEN);
        table->present[e->index] = 1;
        table->count++;
    }
    return ARC_FMT_OK;
}

int arc_facade_table_lookup(void *user, uint16_t facade_number, arc_facade_name_info *out)
{
    if (!user || !out) { return ARC_FMT_EINVAL; }
    if (facade_number >= ARC_FACADE_TABLE_MAX_ENTRIES) { return ARC_FMT_ENOENT; }
    const arc_facade_table *table = (const arc_facade_table *)user;
    if (!table->present[facade_number]) {
        return ARC_FMT_ENOENT;
    }
    out->name = table->names[facade_number];
    return ARC_FMT_OK;
}

int arc_facade_aid_build_key(const arc_facade_aid *aid,
                             arc_facade_name_lookup_fn lookup,
                             void *user,
                             char *buf,
                             size_t cap)
{
    if (!aid || !lookup || !buf || cap == 0) { return ARC_FMT_EINVAL; }
    if (!arc_facade_aid_is_valid(aid)) { return ARC_FMT_ERANGE; }
    arc_facade_name_info info = {0};
    int rc = lookup(user, aid->facade_number, &info);
    if (rc != ARC_FMT_OK) { return rc; }
    if (!info.name || !info.name[0]) { return ARC_FMT_ENOENT; }

    int n = snprintf(buf, cap, "art\\facade\\%s.art", info.name);
    if (n < 0 || (size_t)n >= cap) {
        return ARC_FMT_EINVAL;
    }
    return ARC_FMT_OK;
}

int arc_facade_build_key_from_raw(uint32_t raw,
                                  arc_facade_name_lookup_fn lookup,
                                  void *user,
                                  char *buf,
                                  size_t cap)
{
    arc_facade_aid aid;
    int rc = arc_facade_aid_decode(raw, &aid);
    if (rc != ARC_FMT_OK) { return rc; }
    return arc_facade_aid_build_key(&aid, lookup, user, buf, cap);
}

int arc_facade_aid_build_facwalk_key(const arc_facade_aid *aid,
                                     char *buf,
                                     size_t cap)
{
    if (!aid || !buf || cap == 0) { return ARC_FMT_EINVAL; }
    if (!arc_facade_aid_is_valid(aid)) { return ARC_FMT_ERANGE; }
    int n = snprintf(buf, cap, "art\\facade\\facwalk.%02X", (unsigned)aid->facade_number);
    if (n < 0 || (size_t)n >= cap) {
        return ARC_FMT_EINVAL;
    }
    return ARC_FMT_OK;
}

int arc_facade_build_facwalk_key_from_raw(uint32_t raw,
                                          char *buf,
                                          size_t cap)
{
    arc_facade_aid aid;
    int rc = arc_facade_aid_decode(raw, &aid);
    if (rc != ARC_FMT_OK) { return rc; }
    return arc_facade_aid_build_facwalk_key(&aid, buf, cap);
}

/* ---- Unified tile and facade key dispatch (B-098 / D-111) ------------------ */

int arc_tile_resolve_key_ex(uint32_t raw,
                            const arc_tile_tables *tables,
                            char *out,
                            size_t cap,
                            uint32_t *frame_out)
{
    if (!tables || !out || cap == 0) {
        return ARC_FMT_EINVAL;
    }

    uint8_t type = (uint8_t)((raw >> ARC_TILE_AID_TYPE_SHIFT) & ARC_TILE_AID_TYPE_MASK);
    if (type == ARC_AID_TYPE_TILE) {
        if (!tables->tile_table) {
            return ARC_FMT_EINVAL;
        }
        int rc = arc_tile_build_key_from_raw(raw,
                                             arc_tile_table_lookup,
                                             (void *)tables->tile_table,
                                             out,
                                             cap);
        if (rc != ARC_FMT_OK) {
            return rc;
        }
        if (frame_out) {
            *frame_out = 0;
        }
        if (tables->frame_out) {
            *tables->frame_out = 0;
        }
        return ARC_FMT_OK;
    } else if (type == ARC_AID_TYPE_FACADE) {
        if (!tables->facade_table) {
            return ARC_FMT_EINVAL;
        }
        arc_facade_aid aid;
        int rc = arc_facade_aid_decode(raw, &aid);
        if (rc != ARC_FMT_OK) {
            return rc;
        }
        rc = arc_facade_aid_build_key(&aid,
                                      arc_facade_table_lookup,
                                      (void *)tables->facade_table,
                                      out,
                                      cap);
        if (rc != ARC_FMT_OK) {
            return rc;
        }
        if (frame_out) {
            *frame_out = (uint32_t)aid.frame;
        }
        if (tables->frame_out) {
            *tables->frame_out = (uint32_t)aid.frame;
        }
        return (int)aid.frame;
    }

    return ARC_FMT_EINVAL;
}

int arc_tile_resolve_key(uint32_t raw,
                         const arc_tile_tables *tables,
                         char *out,
                         size_t cap)
{
    return arc_tile_resolve_key_ex(raw, tables, out, cap, tables ? tables->frame_out : NULL);
}
