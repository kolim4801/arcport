/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Object ArtID decoding and art key resolution (B-100, D-115).
 * See objaid.h. */
#include "art/objaid.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Wall piece suffixes per ArcNET EditorWorkspace.cs:143-189 */
static const char * const s_wallPieceSuffixes[] = {
    "bse", "lfc", "bse", "bcl", "bcr", "tcl", "tcr", "uec", "lec",
    "w3l", "w3a", "w3r",
    "w4l", "w4a", "w4b", "w4r",
    "w5l", "w5a", "w5b", "w5c", "w5r",
    "d3l", "d3a", "d3r",
    "d4l", "d4a", "d4b", "d4r",
    "d6l", "d6a", "d6b", "d6c", "d6d", "d6r",
    "p3l", "p3a", "p3r",
    "p4l", "p4a", "p4b", "p4r",
    "p5l", "p5a", "p5b", "p5c", "p5r"
};
#define ARC_WALL_PIECE_COUNT (sizeof(s_wallPieceSuffixes) / sizeof(s_wallPieceSuffixes[0]))

/* Critter code tables per ArcNET EditorWorkspace.cs:122-142 */
static const char * const s_critterBodyTypeCodes[] = { "HM", "DF", "GH", "HG", "EF" };
static const char * const s_critterArmorTypeCodes[] = { "UW", "V1", "LA", "CM", "PM", "RB", "PC", "BN", "CD" };
static const char s_critterGenderCodes[] = { 'F', 'M', 'X' };
static const char s_critterShieldCodes[] = { 'X', 'S' };
static const char s_critterWeaponTypeCodes[] = {
    'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'X', 'Y', 'N', 'Z'
};
static const char s_eyeCandyTypeCodes[] = { 'F', 'B', 'U' };

void arc_objaid_decode(uint32_t aid, arc_objaid_fields *out)
{
    if (!out) { return; }
    memset(out, 0, sizeof *out);

    out->raw = aid;
    out->type = (uint8_t)((aid >> 28) & 0xFu);

    /* ArtNum per ArcNET ArtId.cs */
    switch (out->type) {
        case ARC_OBJAID_TYPE_TILE:
        case ARC_OBJAID_TYPE_WALL:
        case ARC_OBJAID_TYPE_CRITTER:
        case ARC_OBJAID_TYPE_MONSTER:
            out->art_num = 0;
            break;
        case ARC_OBJAID_TYPE_UNIQUE_NPC:
            out->art_num = (int32_t)((aid >> 12) & 0x7Fu);
            break;
        case ARC_OBJAID_TYPE_ITEM:
            out->art_num = (int32_t)((aid >> 17) & 0x7FFu);
            break;
        case ARC_OBJAID_TYPE_INTERFACE:
            out->art_num = (int32_t)((aid >> 16) & 0xFFFu);
            break;
        default:
            out->art_num = (int32_t)((aid >> 19) & 0x1FFu);
            break;
    }

    /* FrameIndex per ArcNET ArtId.cs */
    switch (out->type) {
        case ARC_OBJAID_TYPE_TILE:
        case ARC_OBJAID_TYPE_WALL:
        case ARC_OBJAID_TYPE_ITEM:
            out->frame_index = 0;
            break;
        case ARC_OBJAID_TYPE_INTERFACE:
        case ARC_OBJAID_TYPE_MISC:
            out->frame_index = (aid >> 8) & 0xFFu;
            break;
        case ARC_OBJAID_TYPE_FACADE:
            out->frame_index = (aid >> 1) & 0x3FFu;
            break;
        case ARC_OBJAID_TYPE_LIGHT:
        case ARC_OBJAID_TYPE_EYE_CANDY:
            out->frame_index = (aid >> 12) & 0x7Fu;
            break;
        default:
            out->frame_index = (aid >> 14) & 0x1Fu;
            break;
    }

    /* PaletteIndex per ArcNET ArtId.cs */
    switch (out->type) {
        case ARC_OBJAID_TYPE_TILE:
        case ARC_OBJAID_TYPE_LIGHT:
        case ARC_OBJAID_TYPE_FACADE:
            out->palette_index = 0;
            break;
        default:
            out->palette_index = (uint8_t)((aid >> 4) & 0x3u);
            break;
    }

    /* Type-specific field extractions */
    out->wall_structure_index = (uint8_t)((aid >> 20) & 0xFFu);
    out->wall_piece           = (uint8_t)((aid >> 14) & 0x3Fu);
    out->wall_rotation        = (uint8_t)((aid >> 11) & 0x7u);
    out->wall_variation       = (uint8_t)((aid >> 8) & 0x3u);
    out->wall_damage          = (uint16_t)(aid & 0x480u);

    out->critter_body_type    = (uint8_t)((aid >> 24) & 0x7u);
    out->critter_gender       = (uint8_t)((aid >> 27) & 0x1u);
    if (out->type == ARC_OBJAID_TYPE_MONSTER) {
        out->critter_armor_type = (uint8_t)((aid >> 20) & 0x7u);
    } else {
        out->critter_armor_type = (uint8_t)((aid >> 20) & 0xFu);
    }
    out->critter_shield       = (uint8_t)((aid >> 19) & 0x1u);
    out->critter_weapon       = (uint8_t)(aid & 0xFu);
    out->critter_animation    = (uint8_t)((aid >> 6) & 0x1Fu);
    out->monster_species      = (uint8_t)((aid >> 23) & 0x1Fu);
    out->unique_npc_number    = (uint8_t)((aid >> 20) & 0xFFu);

    out->portal_num           = (uint16_t)((aid >> 19) & 0x1FFu);
    out->portal_type          = (uint8_t)((aid >> 10) & 0x1u);
    out->portal_damaged       = (uint8_t)((aid & 0x200u) != 0);

    out->scenery_num          = (uint16_t)((aid >> 19) & 0x1FFu);
    out->scenery_type         = (uint8_t)((aid >> 6) & 0x1Fu);

    out->item_num             = (uint16_t)((aid >> 17) & 0x7FFu);
    out->item_subtype         = (uint8_t)((aid >> 6) & 0xFu);
    out->item_type            = (uint8_t)(aid & 0xFu);
    out->item_disposition     = (uint8_t)((aid >> 12) & 0x3u);
    out->item_armor_coverage  = (uint8_t)((aid >> 14) & 0x7u);

    out->roof_num             = (uint16_t)((aid >> 19) & 0x1FFu);
    out->roof_fill            = (uint8_t)((aid >> 13) & 0x1u);
    out->roof_fade            = (uint8_t)((aid >> 12) & 0x1u);
    out->roof_mirrored        = (uint8_t)(aid & 0x1u);

    out->facade_number        = (uint16_t)(((aid >> 17) & 0xFFu) + (((aid >> 27) & 0x1u) << 8));
    out->facade_frame         = (uint16_t)((aid >> 1) & 0x3FFu);

    out->eye_candy_msg_idx    = (uint16_t)((aid >> 19) & 0x1FFu);
    out->eye_candy_type       = (uint8_t)((aid >> 6) & 0x3u);
    out->eye_candy_translucent= (uint8_t)((aid >> 8) & 0x1u);
}

int arc_objaid_encode(const arc_objaid_fields *in, uint32_t *out)
{
    if (!in || !out) { return ARC_FMT_EINVAL; }

    uint32_t raw = (uint32_t)(in->type & 0xFu) << 28;
    switch (in->type) {
        case ARC_OBJAID_TYPE_TILE:
            /* Tiles do not encode via object fields */
            raw |= (in->raw & 0x0FFFFFFFu);
            break;

        case ARC_OBJAID_TYPE_WALL:
            raw |= ((uint32_t)in->wall_structure_index << 20) |
                   ((uint32_t)(in->wall_piece & 0x3Fu) << 14) |
                   ((uint32_t)(in->wall_rotation & 0x7u) << 11) |
                   ((uint32_t)(in->wall_variation & 0x3u) << 8) |
                   (in->wall_damage & 0x480u) |
                   ((uint32_t)(in->palette_index & 0x3u) << 4);
            break;

        case ARC_OBJAID_TYPE_CRITTER:
            raw |= ((uint32_t)(in->critter_gender & 1u) << 27) |
                   ((uint32_t)(in->critter_body_type & 7u) << 24) |
                   ((uint32_t)(in->critter_armor_type & 0xFu) << 20) |
                   ((uint32_t)(in->critter_shield & 1u) << 19) |
                   ((uint32_t)(in->frame_index & 0x1Fu) << 14) |
                   ((uint32_t)(in->wall_rotation & 7u) << 11) |
                   ((uint32_t)(in->critter_animation & 0x1Fu) << 6) |
                   ((uint32_t)(in->palette_index & 3u) << 4) |
                   (in->critter_weapon & 0xFu);
            break;

        case ARC_OBJAID_TYPE_PORTAL:
            raw |= ((uint32_t)(in->portal_num & 0x1FFu) << 19) |
                   ((uint32_t)(in->frame_index & 0x1Fu) << 14) |
                   ((uint32_t)(in->wall_rotation & 7u) << 11) |
                   ((uint32_t)(in->portal_type & 1u) << 10) |
                   (in->portal_damaged ? 0x200u : 0u) |
                   ((uint32_t)(in->palette_index & 3u) << 4);
            break;

        case ARC_OBJAID_TYPE_SCENERY:
        case ARC_OBJAID_TYPE_CONTAINER:
            raw |= ((uint32_t)(in->scenery_num & 0x1FFu) << 19) |
                   ((uint32_t)(in->frame_index & 0x1Fu) << 14) |
                   ((uint32_t)(in->wall_rotation & 7u) << 11) |
                   ((uint32_t)(in->scenery_type & 0x1Fu) << 6) |
                   ((uint32_t)(in->palette_index & 3u) << 4);
            break;

        case ARC_OBJAID_TYPE_INTERFACE:
            raw |= ((uint32_t)(in->art_num & 0xFFFu) << 16) |
                   ((uint32_t)(in->frame_index & 0xFFu) << 8) |
                   ((uint32_t)(in->palette_index & 3u) << 4);
            break;

        case ARC_OBJAID_TYPE_ITEM:
            raw |= ((uint32_t)(in->item_num & 0x7FFu) << 17) |
                   ((uint32_t)(in->item_armor_coverage & 7u) << 14) |
                   ((uint32_t)(in->item_disposition & 3u) << 12) |
                   ((uint32_t)(in->item_subtype & 0xFu) << 6) |
                   ((uint32_t)(in->palette_index & 3u) << 4) |
                   (in->item_type & 0xFu);
            break;

        case ARC_OBJAID_TYPE_MISC:
            raw |= ((uint32_t)(in->art_num & 0x1FFu) << 19) |
                   ((uint32_t)(in->frame_index & 0xFFu) << 8) |
                   ((uint32_t)(in->palette_index & 3u) << 4);
            break;

        case ARC_OBJAID_TYPE_LIGHT:
            raw |= ((uint32_t)(in->art_num & 0x1FFu) << 19) |
                   ((uint32_t)(in->frame_index & 0x7Fu) << 12);
            break;

        case ARC_OBJAID_TYPE_ROOF:
            raw |= ((uint32_t)(in->roof_num & 0x1FFu) << 19) |
                   ((uint32_t)(in->frame_index & 0x1Fu) << 14) |
                   ((uint32_t)(in->roof_fill & 1u) << 13) |
                   ((uint32_t)(in->roof_fade & 1u) << 12) |
                   ((uint32_t)(in->palette_index & 3u) << 4) |
                   (in->roof_mirrored & 1u);
            break;

        case ARC_OBJAID_TYPE_FACADE:
            raw |= (((uint32_t)in->facade_number & 0x100u) << 19) |
                   (((uint32_t)in->facade_number & 0xFFu) << 17) |
                   ((uint32_t)(in->facade_frame & 0x3FFu) << 1);
            break;

        case ARC_OBJAID_TYPE_MONSTER:
            raw |= ((uint32_t)(in->monster_species & 0x1Fu) << 23) |
                   ((uint32_t)(in->critter_armor_type & 7u) << 20) |
                   ((uint32_t)(in->critter_shield & 1u) << 19) |
                   ((uint32_t)(in->frame_index & 0x1Fu) << 14) |
                   ((uint32_t)(in->wall_rotation & 7u) << 11) |
                   ((uint32_t)(in->critter_animation & 0x1Fu) << 6) |
                   ((uint32_t)(in->palette_index & 3u) << 4) |
                   (in->critter_weapon & 0xFu);
            break;

        case ARC_OBJAID_TYPE_UNIQUE_NPC:
            raw |= ((uint32_t)(in->unique_npc_number & 0xFFu) << 20) |
                   ((uint32_t)(in->critter_shield & 1u) << 19) |
                   ((uint32_t)(in->frame_index & 0x1Fu) << 14) |
                   ((uint32_t)(in->wall_rotation & 7u) << 11) |
                   ((uint32_t)(in->critter_animation & 0x1Fu) << 6) |
                   ((uint32_t)(in->palette_index & 3u) << 4) |
                   (in->critter_weapon & 0xFu);
            break;

        case ARC_OBJAID_TYPE_EYE_CANDY:
            raw |= ((uint32_t)(in->eye_candy_msg_idx & 0x1FFu) << 19) |
                   ((uint32_t)(in->frame_index & 0x7Fu) << 12) |
                   ((uint32_t)(in->eye_candy_translucent & 1u) << 8) |
                   ((uint32_t)(in->eye_candy_type & 3u) << 6) |
                   ((uint32_t)(in->palette_index & 3u) << 4);
            break;

        default:
            return ARC_FMT_EINVAL;
    }

    *out = raw;
    return ARC_FMT_OK;
}

/* Parse a single mes table by path (trying backslash then slash) */
static arc_mes *load_mes(arc_map_source src, const char *p_back, const char *p_fwd)
{
    if (!src.read) { return NULL; }
    void *data = NULL;
    size_t size = 0;
    if (src.read(src.ctx, p_back, &data, &size) != 0) {
        if (!p_fwd || src.read(src.ctx, p_fwd, &data, &size) != 0) {
            return NULL;
        }
    }
    int err = 0;
    arc_mes *m = arc_mes_parse((const uint8_t *)data, size, &err);
    free(data);
    return m;
}

static void parse_wall_structures(arc_objaid_tables *t)
{
    if (!t || !t->wall_structure_mes) { return; }
    size_t count = arc_mes_count(t->wall_structure_mes);
    for (size_t i = 0; i < count; i++) {
        const arc_mes_entry *e = arc_mes_at(t->wall_structure_mes, i);
        if (!e || e->index < 0 || e->index >= ARC_WALL_MAX_STRUCTURES) {
            continue;
        }
        /* Tokenize e->text into two tokens */
        const char *p = e->text;
        size_t rem = e->text_len;
        while (rem > 0 && (*p == ' ' || *p == '\t')) { p++; rem--; }
        if (rem < 3) { continue; }

        /* First token: interior */
        size_t tok1_len = 0;
        while (tok1_len < rem && p[tok1_len] != ' ' && p[tok1_len] != '\t') { tok1_len++; }
        if (tok1_len < 3) { continue; }
        if (p[0] == '.' || p[0] == '/' || p[0] == '\\') { continue; }
        if (tok1_len >= 3 && (p[0] == 'n' || p[0] == 'N') &&
                             (p[1] == 'u' || p[1] == 'U') &&
                             (p[2] == 'l' || p[2] == 'L')) {
            continue;
        }

        /* Second token: exterior */
        const char *p2 = p + tok1_len;
        size_t rem2 = rem - tok1_len;
        while (rem2 > 0 && (*p2 == ' ' || *p2 == '\t')) { p2++; rem2--; }
        if (rem2 < 3) { continue; }
        size_t tok2_len = 0;
        while (tok2_len < rem2 && p2[tok2_len] != ' ' && p2[tok2_len] != '\t') { tok2_len++; }
        if (tok2_len < 3) { continue; }
        if (p2[0] == '.' || p2[0] == '/' || p2[0] == '\\') { continue; }
        if (tok2_len >= 3 && (p2[0] == 'n' || p2[0] == 'N') &&
                             (p2[1] == 'u' || p2[1] == 'U') &&
                             (p2[2] == 'l' || p2[2] == 'L')) {
            continue;
        }

        arc_wall_structure_side *side = &t->wall_structures[e->index];
        memcpy(side->interior, p, 3);
        side->interior[3] = '\0';
        memcpy(side->exterior, p2, 3);
        side->exterior[3] = '\0';
        side->valid = 1;
    }
}

int arc_objaid_tables_init(arc_objaid_tables *t, arc_map_source src)
{
    if (!t) { return ARC_FMT_EINVAL; }
    memset(t, 0, sizeof *t);

    t->scenery_mes        = load_mes(src, "art\\scenery\\scenery.mes", "art/scenery/scenery.mes");
    t->portal_mes         = load_mes(src, "art\\portal\\portal.mes", "art/portal/portal.mes");
    t->container_mes      = load_mes(src, "art\\container\\container.mes", "art/container/container.mes");
    t->monster_mes        = load_mes(src, "art\\monster\\monster.mes", "art/monster/monster.mes");
    t->unique_npc_mes     = load_mes(src, "art\\unique_npc\\unique_npc.mes", "art/unique_npc/unique_npc.mes");
    t->eye_candy_mes      = load_mes(src, "art\\eye_candy\\eye_candy.mes", "art/eye_candy/eye_candy.mes");
    t->interface_mes      = load_mes(src, "art\\interface\\interface.mes", "art/interface/interface.mes");
    t->item_ground_mes    = load_mes(src, "art\\item\\item_ground.mes", "art/item/item_ground.mes");
    t->item_inven_mes     = load_mes(src, "art\\item\\item_inven.mes", "art/item/item_inven.mes");
    t->item_paper_mes     = load_mes(src, "art\\item\\item_paper.mes", "art/item/item_paper.mes");
    t->item_schematic_mes = load_mes(src, "art\\item\\item_schematic.mes", "art/item/item_schematic.mes");
    t->light_mes          = load_mes(src, "art\\light\\light.mes", "art/light/light.mes");
    t->roofname_mes       = load_mes(src, "art\\roof\\roofname.mes", "art/roof/roofname.mes");
    t->wall_structure_mes = load_mes(src, "art\\wall\\structure.mes", "art/wall/structure.mes");
    t->wall_name_mes      = load_mes(src, "art\\wall\\wallname.mes", "art/wall/wallname.mes");
    t->facade_name_mes    = load_mes(src, "art\\facade\\facadename.mes", "art/facade/facadename.mes");

    parse_wall_structures(t);

    arc_mes *tilename_mes = load_mes(src, "art\\tile\\tilename.mes", "art/tile/tilename.mes");
    if (tilename_mes) {
        if (arc_tile_table_init_from_mes(&t->tile_table, tilename_mes) == ARC_FMT_OK) {
            t->tile_table_loaded = 1;
        }
        arc_mes_free(tilename_mes);
    }

    return ARC_FMT_OK;
}

void arc_objaid_tables_free(arc_objaid_tables *t)
{
    if (!t) { return; }
    if (t->scenery_mes)        { arc_mes_free(t->scenery_mes); }
    if (t->portal_mes)         { arc_mes_free(t->portal_mes); }
    if (t->container_mes)      { arc_mes_free(t->container_mes); }
    if (t->monster_mes)        { arc_mes_free(t->monster_mes); }
    if (t->unique_npc_mes)     { arc_mes_free(t->unique_npc_mes); }
    if (t->eye_candy_mes)      { arc_mes_free(t->eye_candy_mes); }
    if (t->interface_mes)      { arc_mes_free(t->interface_mes); }
    if (t->item_ground_mes)    { arc_mes_free(t->item_ground_mes); }
    if (t->item_inven_mes)     { arc_mes_free(t->item_inven_mes); }
    if (t->item_paper_mes)     { arc_mes_free(t->item_paper_mes); }
    if (t->item_schematic_mes) { arc_mes_free(t->item_schematic_mes); }
    if (t->light_mes)          { arc_mes_free(t->light_mes); }
    if (t->roofname_mes)       { arc_mes_free(t->roofname_mes); }
    if (t->wall_structure_mes) { arc_mes_free(t->wall_structure_mes); }
    if (t->wall_name_mes)      { arc_mes_free(t->wall_name_mes); }
    if (t->facade_name_mes)    { arc_mes_free(t->facade_name_mes); }
    memset(t, 0, sizeof *t);
}

/* Helper to extract trimmed tokens and test existence via callback */
static int probe_file(arc_objaid_exists_fn exists_cb, void *user, const char *path)
{
    if (!exists_cb || !path) { return 0; }
    return exists_cb(user, path) > 0 ? 1 : 0;
}

static int path_norm_eq(const char *a, const char *b)
{
    if (!a || !b) { return a == b; }
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') { ca = (char)(ca + ('a' - 'A')); }
        if (cb >= 'A' && cb <= 'Z') { cb = (char)(cb + ('a' - 'A')); }
        if (ca == '/') { ca = '\\'; }
        if (cb == '/') { cb = '\\'; }
        if (ca != cb) { return 0; }
    }
    return (*a == '\0' && *b == '\0');
}

/* Extract first whitespace-delimited token from message text per ArcNET
 * (TryGetFirstMessageToken, EditorWorkspace.cs:3757-3765). Trims leading
 * whitespace. Returns token length, or 0 on empty/overflow. */
static int extract_first_token(const char *text, size_t text_len, char *out_tok, size_t cap)
{
    if (!text || text_len == 0 || !out_tok || cap == 0) {
        return 0;
    }

    const char *start = text;
    size_t len = text_len;
    while (len > 0 && (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')) {
        start++;
        len--;
    }
    if (len == 0) { return 0; }

    size_t tok_len = 0;
    while (tok_len < len &&
           start[tok_len] != ' ' && start[tok_len] != '\t' &&
           start[tok_len] != '\r' && start[tok_len] != '\n') {
        tok_len++;
    }
    if (tok_len == 0 || tok_len >= cap) { return 0; }

    memcpy(out_tok, start, tok_len);
    out_tok[tok_len] = '\0';
    return (int)tok_len;
}

/* Bounded copy (GCC 14 -Wformat-truncation at -O3 cannot see that snprintf
 * "%s" truncation here is intended; same semantics: cap-1 chars + NUL). */
static void copy_bounded_name(char *dst, const char *src, size_t cap)
{
    const char *nul = memchr(src, '\0', cap - 1);
    size_t n = nul ? (size_t)(nul - src) : cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Extract first token and resolve candidate art path from message entry text
 * per ArcNET (EditorWorkspace.cs:2704, 3727-3755, 3757-3765, TryGetFirstMessageToken).
 * Canonical keys use backslashes: e.g. "art\scenery\scn0001.art". Never produces whitespace. */
static int resolve_message_entry_path(const char *text,
                                      size_t text_len,
                                      const char *root_prefix,
                                      arc_objaid_exists_fn exists_cb,
                                      void *user,
                                      char *out_path,
                                      size_t cap)
{
    if (!text || text_len == 0 || !root_prefix || !out_path || cap == 0) {
        return 0;
    }

    char tok[256];
    int tok_len = extract_first_token(text, text_len, tok, sizeof tok);
    if (tok_len == 0 || tok_len >= (int)(sizeof(tok) - 5)) { return 0; }
    size_t first_tok_len = (size_t)tok_len;

    /* Normalize slashes to backslash */
    for (size_t i = 0; i < first_tok_len; i++) {
        if (tok[i] == '/') { tok[i] = '\\'; }
    }

    /* Check for .art extension */
    int has_art_ext = 0;
    if (first_tok_len >= 4 &&
        (tok[first_tok_len - 4] == '.') &&
        (tok[first_tok_len - 3] == 'a' || tok[first_tok_len - 3] == 'A') &&
        (tok[first_tok_len - 2] == 'r' || tok[first_tok_len - 2] == 'R') &&
        (tok[first_tok_len - 1] == 't' || tok[first_tok_len - 1] == 'T')) {
        has_art_ext = 1;
    }

    if (!has_art_ext) {
        /* If token contains backslash or dot, invalid for auto-ext */
        if (strchr(tok, '\\') != NULL || strchr(tok, '.') != NULL) {
            return 0;
        }
        strcat(tok, ".art");
    }

    /* Build full path */
    char full[512];
    if (strncmp(tok, "art\\", 4) == 0 || strncmp(tok, "ART\\", 4) == 0) {
        snprintf(full, sizeof full, "%s", tok);
    } else {
        snprintf(full, sizeof full, "%s\\%s", root_prefix, tok);
    }

    copy_bounded_name(out_path, full, cap);
    if (probe_file(exists_cb, user, full)) {
        return 1; /* exists! */
    }

    return 2; /* key produced, but file not confirmed present */
}

/* Helper to normalize critter animated equipment */
static void normalize_animated_equipment(int *shield, int *weapon, int animation)
{
    if (animation == 23 /* Stunned */) {
        *weapon = 1 /* Unarmed */;
        *shield = 0;
        return;
    }
    if (*weapon == 1 && (animation == 3 /* StealthWalk */ || animation == 5 /* ConcealFidget */)) {
        *weapon = 0;
    } else if (animation >= 6 /* Run */ && animation <= 19 /* SeveredLeg */) {
        *weapon = 0;
        *shield = 0;
    } else if (animation == 1 /* Walk */) {
        *shield = 0;
    }
}

/* Helper to resolve Wall (type 1) */
static int resolve_wall(const arc_objaid_tables *tables,
                        uint32_t aid,
                        arc_objaid_exists_fn exists_cb,
                        void *user,
                        arc_objaid_result *out)
{
    if (!tables || !tables->wall_structure_mes) {
        out->table_missing = 1;
        return ARC_FMT_ENOENT;
    }

    int structure_index = (int)((aid >> 20) & 0xFFu);
    int piece           = (int)((aid >> 14) & 0x3Fu);
    int rotation        = (int)((aid >> 11) & 0x7u);
    int variation       = (int)((aid >> 8) & 0x3u);
    int damage          = (int)(aid & 0x480u);

    /* NormalizeWallDamageAndPiece (ArcNET EditorWorkspace.cs:4032) */
    if (rotation == 2 || rotation == 3 || rotation == 6 || rotation == 7) {
        int rotated = 0;
        if (damage & 0x400) { rotated |= 0x80; }
        if (damage & 0x80)  { rotated |= 0x400; }
        damage = rotated;
    }
    if (damage & 0x400) {
        damage = 0x400;
        if (piece == 7) { piece = 0; }
    } else if (damage & 0x80) {
        damage = 0x80;
        if (piece == 8) { piece = 0; }
    } else {
        damage = 0;
    }

    if (structure_index >= ARC_WALL_MAX_STRUCTURES ||
        !tables->wall_structures[structure_index].valid ||
        piece >= (int)ARC_WALL_PIECE_COUNT) {
        return ARC_FMT_ENOENT;
    }

    const arc_wall_structure_side *side = &tables->wall_structures[structure_index];
    const char *base_name = (rotation / 2 == 0 || rotation / 2 == 3) ? side->interior : side->exterior;

    char damage_char = 'U';
    if (damage & 0x400) {
        damage_char = 'L';
    } else if (damage & 0x80) {
        damage_char = (piece >= 2 && piece <= 6) ? 'L' : 'R';
    }

    /* 1. Try primary candidate */
    snprintf(out->path, sizeof out->path, "art\\wall\\%s%s%c%d.art",
             base_name, s_wallPieceSuffixes[piece], damage_char, variation);
    out->branch = ARC_OBJAID_BRANCH_WALL_PRIMARY;
    out->key_found = 1;

    if (probe_file(exists_cb, user, out->path)) {
        out->file_exists = 1;
        return ARC_FMT_OK;
    }

    /* 2. Fallbacks for damaged variants */
    if (damage_char == 'L') {
        char alt[260];
        snprintf(alt, sizeof alt, "art\\wall\\%s%sR%d.art", base_name, s_wallPieceSuffixes[piece], variation);
        if (probe_file(exists_cb, user, alt)) {
            strcpy(out->path, alt);
            out->branch = ARC_OBJAID_BRANCH_WALL_OPPOSITE;
            out->file_exists = 1;
            return ARC_FMT_OK;
        }
    } else if (damage_char == 'R') {
        char alt[260];
        snprintf(alt, sizeof alt, "art\\wall\\%s%sL%d.art", base_name, s_wallPieceSuffixes[piece], variation);
        if (probe_file(exists_cb, user, alt)) {
            strcpy(out->path, alt);
            out->branch = ARC_OBJAID_BRANCH_WALL_OPPOSITE;
            out->file_exists = 1;
            return ARC_FMT_OK;
        }
    }

    if (damage_char != 'U') {
        char alt[260];
        snprintf(alt, sizeof alt, "art\\wall\\%s%sU%d.art", base_name, s_wallPieceSuffixes[piece], variation);
        if (probe_file(exists_cb, user, alt)) {
            strcpy(out->path, alt);
            out->branch = ARC_OBJAID_BRANCH_WALL_UNDAMAGED;
            out->file_exists = 1;
            return ARC_FMT_OK;
        }
    }

    return ARC_FMT_OK;
}

static int probe_formatted_art(arc_objaid_exists_fn exists_cb,
                               void *user,
                               const char *path,
                               arc_objaid_result *out,
                               arc_objaid_branch branch)
{
    if (probe_file(exists_cb, user, path)) {
        strcpy(out->path, path);
        out->branch = branch;
        out->key_found = 1;
        out->file_exists = 1;
        return 1;
    }
    return 0;
}

static int try_critter_variant(int body_type,
                               int gender,
                               int armor,
                               int shield,
                               int weapon,
                               int animation,
                               arc_objaid_exists_fn exists_cb,
                               void *user,
                               arc_objaid_result *out)
{
    if (body_type == 4 && gender == 0) {
        body_type = 0;
    }
    if (armor == 4 || armor == 6) {
        gender = 1;
        if (body_type == 4) { body_type = 0; }
        else if (body_type == 2) { body_type = 1; }
    }
    if (animation == 24) {
        armor = 0;
        shield = 0;
        weapon = 0;
        gender = 0;
    } else {
        normalize_animated_equipment(&shield, &weapon, animation);
    }

    if (body_type < 0 || body_type >= 5 ||
        gender < 0 || gender >= 2 ||
        armor < 0 || armor >= 9 ||
        shield < 0 || shield >= 2 ||
        weapon < 0 || weapon >= 15 ||
        animation < 0 || animation >= 26) {
        return 0;
    }

    const char *body_code = s_critterBodyTypeCodes[body_type];
    char gender_code = (armor == 4 || armor == 6 || animation == 24) ? 'X' : s_critterGenderCodes[gender];
    const char *armor_code = (animation == 24) ? "XX" : s_critterArmorTypeCodes[armor];
    char shield_code = s_critterShieldCodes[shield];
    int weapon_idx = (weapon == 7 && shield == 1) ? 3 : weapon;
    char weapon_code = s_critterWeaponTypeCodes[weapon_idx];
    char anim_code = (char)('a' + animation);

    char path[260];
    snprintf(path, sizeof path,
             "art\\critter\\%s%c\\%s%c%s%c%c%c.art",
             body_code, gender_code,
             body_code, gender_code, armor_code, shield_code, weapon_code, anim_code);

    return probe_formatted_art(exists_cb, user, path, out, ARC_OBJAID_BRANCH_CRITTER_FALLBACK_UNARMED);
}

static int try_critter_anim_fallbacks(int body_type,
                                      int gender,
                                      int armor,
                                      int orig_shield,
                                      int orig_weapon,
                                      int orig_anim,
                                      arc_objaid_exists_fn exists_cb,
                                      void *user,
                                      arc_objaid_result *out)
{
    if (try_critter_variant(body_type, gender, armor, orig_shield, orig_weapon, orig_anim,
                            exists_cb, user, out)) {
        return 1;
    }

    if (orig_anim == 0 || orig_anim == 1) {
        if (orig_weapon == 0) {
            if (try_critter_variant(body_type, gender, armor, orig_shield, 1, orig_anim,
                                    exists_cb, user, out)) {
                return 1;
            }
        } else {
            if ((orig_shield == 1 &&
                 try_critter_variant(body_type, gender, armor, 0, orig_weapon, orig_anim,
                                     exists_cb, user, out)) ||
                try_critter_variant(body_type, gender, armor, 0, 0, orig_anim,
                                    exists_cb, user, out) ||
                try_critter_variant(body_type, gender, armor, 0, 1, orig_anim,
                                    exists_cb, user, out)) {
                return 1;
            }
        }
    }

    if (orig_anim == 3) {
        if (try_critter_variant(body_type, gender, armor, orig_shield, orig_weapon, 1,
                                exists_cb, user, out) ||
            try_critter_variant(body_type, gender, armor, 0, 0, 1, exists_cb, user, out)) {
            return 1;
        }
    }

    if (orig_anim == 5) {
        if (try_critter_variant(body_type, gender, armor, orig_shield, orig_weapon, 0,
                                exists_cb, user, out) ||
            try_critter_variant(body_type, gender, armor, 0, 0, 0, exists_cb, user, out)) {
            return 1;
        }
    }

    if (orig_anim == 6) {
        if (try_critter_variant(body_type, gender, armor, 0, 0, 1, exists_cb, user, out) ||
            try_critter_variant(body_type, gender, armor, 0, 0, 0, exists_cb, user, out)) {
            return 1;
        }
    }

    if (orig_anim == 20 || orig_anim == 21) {
        if (orig_weapon == 0) {
            if (try_critter_variant(body_type, gender, armor, orig_shield, 1, orig_anim,
                                    exists_cb, user, out) ||
                try_critter_variant(body_type, gender, armor, 0, 1, orig_anim,
                                    exists_cb, user, out)) {
                return 1;
            }
        }
        if (orig_shield == 1) {
            if (try_critter_variant(body_type, gender, armor, 0, orig_weapon, orig_anim,
                                    exists_cb, user, out)) {
                return 1;
            }
        }
        if (orig_anim == 21) {
            if (try_critter_variant(body_type, gender, armor, orig_shield, orig_weapon, 20,
                                    exists_cb, user, out) ||
                try_critter_variant(body_type, gender, armor, 0, orig_weapon, 20,
                                    exists_cb, user, out) ||
                try_critter_variant(body_type, gender, armor, orig_shield, 1, 20,
                                    exists_cb, user, out) ||
                try_critter_variant(body_type, gender, armor, 0, 1, 20,
                                    exists_cb, user, out)) {
                return 1;
            }
        }
        if (try_critter_variant(body_type, gender, armor, 0, 1, 20, exists_cb, user, out)) {
            return 1;
        }
    }

    if (orig_anim >= 17 && orig_anim <= 19) {
        if (try_critter_variant(body_type, gender, armor, 0, 0, 7, exists_cb, user, out)) {
            return 1;
        }
    }

    return 0;
}

static int try_actor_variant(const char *subdir,
                             const char *actor_name,
                             int is_monster,
                             int armor,
                             int shield,
                             int weapon,
                             int animation,
                             arc_objaid_exists_fn exists_cb,
                             void *user,
                             arc_objaid_result *out,
                             arc_objaid_branch branch)
{
    if (animation == 24) {
        if (is_monster) { armor = 0; }
        shield = 0;
        weapon = 0;
    } else {
        normalize_animated_equipment(&shield, &weapon, animation);
    }

    if (shield < 0 || shield >= 2 ||
        weapon < 0 || weapon >= 15 ||
        animation < 0 || animation >= 26 ||
        (is_monster && (armor < 0 || armor >= 9))) {
        return 0;
    }

    char shield_code = s_critterShieldCodes[shield];
    int weapon_idx = (weapon == 7 && shield == 1) ? 3 : weapon;
    char weapon_code = s_critterWeaponTypeCodes[weapon_idx];
    char anim_code = (char)('a' + animation);

    char path[260];
    if (is_monster) {
        const char *armor_code = (animation == 24) ? "XX" : s_critterArmorTypeCodes[armor];
        snprintf(path, sizeof path,
                 "art\\%s\\%s\\%s%s%c%c%c.art",
                 subdir, actor_name, actor_name, armor_code, shield_code, weapon_code, anim_code);
    } else {
        snprintf(path, sizeof path,
                 "art\\%s\\%s\\%s%c%c%c.art",
                 subdir, actor_name, actor_name, shield_code, weapon_code, anim_code);
    }

    return probe_formatted_art(exists_cb, user, path, out, branch);
}

static int try_actor_anim_fallbacks(const char *subdir,
                                    const char *actor_name,
                                    int is_monster,
                                    int armor,
                                    int orig_shield,
                                    int orig_weapon,
                                    int orig_anim,
                                    arc_objaid_exists_fn exists_cb,
                                    void *user,
                                    arc_objaid_result *out,
                                    arc_objaid_branch branch)
{
    if (orig_anim == 0 || orig_anim == 1) {
        if (orig_weapon == 0) {
            if (try_actor_variant(subdir, actor_name, is_monster, armor, orig_shield, 1, orig_anim,
                                  exists_cb, user, out, branch)) {
                return 1;
            }
        } else {
            if ((orig_shield == 1 &&
                 try_actor_variant(subdir, actor_name, is_monster, armor, 0, orig_weapon, orig_anim,
                                   exists_cb, user, out, branch)) ||
                try_actor_variant(subdir, actor_name, is_monster, armor, 0, 0, orig_anim,
                                  exists_cb, user, out, branch) ||
                try_actor_variant(subdir, actor_name, is_monster, armor, 0, 1, orig_anim,
                                  exists_cb, user, out, branch)) {
                return 1;
            }
        }
    }

    if (orig_anim == 3 || orig_anim == 6) {
        if (try_actor_variant(subdir, actor_name, is_monster, armor, 0, 0, 1,
                              exists_cb, user, out, branch)) {
            return 1;
        }
    }

    if (orig_anim == 5) {
        if (try_actor_variant(subdir, actor_name, is_monster, armor, 0, 0, 0,
                              exists_cb, user, out, branch)) {
            return 1;
        }
    }

    if (orig_anim == 20 || orig_anim == 21) {
        if (try_actor_variant(subdir, actor_name, is_monster, armor, orig_shield, 1, orig_anim,
                              exists_cb, user, out, branch) ||
            try_actor_variant(subdir, actor_name, is_monster, armor, 0, orig_weapon, orig_anim,
                              exists_cb, user, out, branch) ||
            try_actor_variant(subdir, actor_name, is_monster, armor, 0, 1, orig_anim,
                              exists_cb, user, out, branch)) {
            return 1;
        }
        if (orig_anim == 21) {
            if (try_actor_variant(subdir, actor_name, is_monster, armor, orig_shield, orig_weapon, 20,
                                  exists_cb, user, out, branch) ||
                try_actor_variant(subdir, actor_name, is_monster, armor, 0, orig_weapon, 20,
                                  exists_cb, user, out, branch) ||
                try_actor_variant(subdir, actor_name, is_monster, armor, 0, 1, 20,
                                  exists_cb, user, out, branch)) {
                return 1;
            }
        }
    }

    if (orig_anim >= 17 && orig_anim <= 19) {
        if (try_actor_variant(subdir, actor_name, is_monster, armor, 0, 0, 7,
                              exists_cb, user, out, branch)) {
            return 1;
        }
    }

    return 0;
}

/* Helper to resolve Critter (type 2) */
static int resolve_critter(uint32_t aid,
                           arc_objaid_exists_fn exists_cb,
                           void *user,
                           arc_objaid_result *out)
{
    int raw_body   = (int)((aid >> 24) & 0x7u);
    int raw_gender = (int)((aid >> 27) & 0x1u);
    int raw_armor  = (int)((aid >> 20) & 0xFu);
    int raw_shield = (int)((aid >> 19) & 0x1u);
    int raw_weapon = (int)(aid & 0xFu);
    int raw_anim   = (int)((aid >> 6) & 0x1Fu);

    int body_type = raw_body;
    int gender    = raw_gender;
    int armor     = raw_armor;
    int shield    = raw_shield;
    int weapon    = raw_weapon;
    int animation = raw_anim;

    /* NormalizeCritterArtParts (ArcNET EditorWorkspace.cs:4077) */
    if (body_type == 4 /* Elf */ && gender == 0 /* Female */) {
        body_type = 0 /* Human */;
    }
    if (armor == 4 /* Plate */ || armor == 6 /* PlateClassic */) {
        gender = 1 /* Male */;
        if (body_type == 4) { body_type = 0; }
        else if (body_type == 2 /* Halfling */) { body_type = 1 /* Dwarf */; }
    }
    if (animation == 24 /* Explode */) {
        armor = 0;
        shield = 0;
        weapon = 0;
        gender = 0;
    } else {
        normalize_animated_equipment(&shield, &weapon, animation);
    }

    if (body_type >= 5 || armor >= 9 || weapon >= 15) {
        return ARC_FMT_EINVAL;
    }

    const char *body_code = s_critterBodyTypeCodes[body_type];
    char gender_code = (armor == 4 || armor == 6 || animation == 24) ? 'X' : s_critterGenderCodes[gender];
    const char *armor_code = (animation == 24) ? "XX" : s_critterArmorTypeCodes[armor];
    char shield_code = s_critterShieldCodes[shield];
    int weapon_idx = (weapon == 7 && shield == 1) ? 3 : weapon;
    char weapon_code = s_critterWeaponTypeCodes[weapon_idx];
    char anim_code = (char)('a' + animation);

    snprintf(out->path, sizeof out->path,
             "art\\critter\\%s%c\\%s%c%s%c%c%c.art",
             body_code, gender_code,
             body_code, gender_code, armor_code, shield_code, weapon_code, anim_code);
    out->branch = ARC_OBJAID_BRANCH_CRITTER_PRIMARY;
    out->key_found = 1;

    if (probe_file(exists_cb, user, out->path)) {
        out->file_exists = 1;
        return ARC_FMT_OK;
    }

    if (!exists_cb) {
        return ARC_FMT_OK;
    }

    if (try_critter_anim_fallbacks(raw_body, raw_gender, raw_armor, raw_shield, raw_weapon, raw_anim,
                                   exists_cb, user, out)) {
        return ARC_FMT_OK;
    }

    if (raw_body == 3) {
        if (raw_armor == 4) {
            if (try_critter_anim_fallbacks(raw_body, raw_gender, 6, raw_shield, raw_weapon, raw_anim,
                                           exists_cb, user, out)) {
                return ARC_FMT_OK;
            }
        } else if (raw_armor == 3 || raw_armor == 5 || raw_armor == 7) {
            if (try_critter_anim_fallbacks(raw_body, raw_gender, 2, raw_shield, raw_weapon, raw_anim,
                                           exists_cb, user, out) ||
                try_critter_anim_fallbacks(raw_body, raw_gender, 1, raw_shield, raw_weapon, raw_anim,
                                           exists_cb, user, out) ||
                try_critter_anim_fallbacks(raw_body, raw_gender, 8, raw_shield, raw_weapon, raw_anim,
                                           exists_cb, user, out)) {
                return ARC_FMT_OK;
            }
        } else if (raw_armor != 1) {
            if (try_critter_anim_fallbacks(raw_body, raw_gender, 1, raw_shield, raw_weapon, raw_anim,
                                           exists_cb, user, out)) {
                return ARC_FMT_OK;
            }
        }
    }

    if (raw_gender == 0 && raw_body != 0) {
        if (try_critter_anim_fallbacks(0, 0, raw_armor, raw_shield, raw_weapon, raw_anim,
                                       exists_cb, user, out)) {
            return ARC_FMT_OK;
        }
        if (raw_armor != 1 &&
            try_critter_anim_fallbacks(0, 0, 1, raw_shield, raw_weapon, raw_anim,
                                       exists_cb, user, out)) {
            return ARC_FMT_OK;
        }
    }

    return ARC_FMT_OK;
}

/* Helper to resolve Monster (type 12 / 0xC) */
static int resolve_monster(const arc_objaid_tables *tables,
                           uint32_t aid,
                           arc_objaid_exists_fn exists_cb,
                           void *user,
                           arc_objaid_result *out)
{
    if (!tables || !tables->monster_mes) {
        out->table_missing = 1;
        return ARC_FMT_ENOENT;
    }

    int species    = (int)((aid >> 23) & 0x1Fu);
    int raw_armor  = (int)((aid >> 20) & 0x7u);
    int raw_shield = (int)((aid >> 19) & 0x1u);
    int raw_weapon = (int)(aid & 0xFu);
    int raw_anim   = (int)((aid >> 6) & 0x1Fu);

    int armor     = raw_armor;
    int shield    = raw_shield;
    int weapon    = raw_weapon;
    int animation = raw_anim;

    const arc_mes_entry *entry = arc_mes_lookup(tables->monster_mes, species);
    if (!entry) { return ARC_FMT_ENOENT; }

    /* Tokenize name using shared helper */
    char monster_name[64];
    if (extract_first_token(entry->text, entry->text_len, monster_name, sizeof monster_name) == 0) {
        return ARC_FMT_ENOENT;
    }

    if (animation == 24) {
        armor = 0;
        shield = 0;
        weapon = 0;
    } else {
        normalize_animated_equipment(&shield, &weapon, animation);
    }

    if (armor >= 9 || weapon >= 15) { return ARC_FMT_EINVAL; }

    const char *armor_code = (animation == 24) ? "XX" : s_critterArmorTypeCodes[armor];
    char shield_code = s_critterShieldCodes[shield];
    int weapon_idx = (weapon == 7 && shield == 1) ? 3 : weapon;
    char weapon_code = s_critterWeaponTypeCodes[weapon_idx];
    char anim_code = (char)('a' + animation);

    snprintf(out->path, sizeof out->path,
             "art\\monster\\%s\\%s%s%c%c%c.art",
             monster_name, monster_name, armor_code, shield_code, weapon_code, anim_code);
    out->branch = ARC_OBJAID_BRANCH_MONSTER_PRIMARY;
    out->key_found = 1;

    if (probe_file(exists_cb, user, out->path)) {
        out->file_exists = 1;
        return ARC_FMT_OK;
    }

    if (exists_cb) {
        (void)try_actor_anim_fallbacks("monster", monster_name, 1, raw_armor,
                                       raw_shield, raw_weapon, raw_anim,
                                       exists_cb, user, out,
                                       ARC_OBJAID_BRANCH_MONSTER_FALLBACK_UNARMED);
    }

    return ARC_FMT_OK;
}

/* Helper to resolve UniqueNpc (type 13 / 0xD) */
static int resolve_unique_npc(const arc_objaid_tables *tables,
                              uint32_t aid,
                              arc_objaid_exists_fn exists_cb,
                              void *user,
                              arc_objaid_result *out)
{
    if (!tables || !tables->unique_npc_mes) {
        out->table_missing = 1;
        return ARC_FMT_ENOENT;
    }

    int number     = (int)((aid >> 20) & 0xFFu);
    int raw_shield = (int)((aid >> 19) & 0x1u);
    int raw_weapon = (int)(aid & 0xFu);
    int raw_anim   = (int)((aid >> 6) & 0x1Fu);

    int shield    = raw_shield;
    int weapon    = raw_weapon;
    int animation = raw_anim;

    const arc_mes_entry *entry = arc_mes_lookup(tables->unique_npc_mes, number);
    if (!entry) { return ARC_FMT_ENOENT; }

    /* Tokenize name using shared helper */
    char npc_name[64];
    if (extract_first_token(entry->text, entry->text_len, npc_name, sizeof npc_name) == 0) {
        return ARC_FMT_ENOENT;
    }

    if (animation == 24) {
        shield = 0;
        weapon = 0;
    } else {
        normalize_animated_equipment(&shield, &weapon, animation);
    }

    if (weapon >= 15) { return ARC_FMT_EINVAL; }

    char shield_code = s_critterShieldCodes[shield];
    int weapon_idx = (weapon == 7 && shield == 1) ? 3 : weapon;
    char weapon_code = s_critterWeaponTypeCodes[weapon_idx];
    char anim_code = (char)('a' + animation);

    snprintf(out->path, sizeof out->path,
             "art\\unique_npc\\%s\\%s%c%c%c.art",
             npc_name, npc_name, shield_code, weapon_code, anim_code);
    out->branch = ARC_OBJAID_BRANCH_UNIQUE_NPC_PRIMARY;
    out->key_found = 1;

    if (probe_file(exists_cb, user, out->path)) {
        out->file_exists = 1;
        return ARC_FMT_OK;
    }

    if (exists_cb) {
        (void)try_actor_anim_fallbacks("unique_npc", npc_name, 0, 0,
                                       raw_shield, raw_weapon, raw_anim,
                                       exists_cb, user, out,
                                       ARC_OBJAID_BRANCH_UNIQUE_NPC_FALLBACK_UNARMED);
    }

    return ARC_FMT_OK;
}

/* Helper to resolve Portal (type 3) */
static int resolve_portal(const arc_objaid_tables *tables,
                          uint32_t aid,
                          arc_objaid_exists_fn exists_cb,
                          void *user,
                          arc_objaid_result *out)
{
    if (!tables || !tables->portal_mes) {
        out->table_missing = 1;
        return ARC_FMT_ENOENT;
    }

    int num = (int)((aid >> 19) & 0x1FFu);
    int type = (int)((aid >> 10) & 0x1u);
    int msg_idx = (type == 0) ? (num + 1001) : num;

    const arc_mes_entry *e = arc_mes_lookup(tables->portal_mes, msg_idx);
    if (!e) { return ARC_FMT_ENOENT; }

    int rc = resolve_message_entry_path(e->text, e->text_len, "art\\portal", exists_cb, user, out->path, sizeof out->path);
    if (!rc) { return ARC_FMT_ENOENT; }

    out->branch = ARC_OBJAID_BRANCH_PORTAL_UNDAMAGED;
    out->key_found = 1;
    out->file_exists = (rc == 1);

    /* If damaged flag is set (aid & 0x200), try damaged variant (change 6th char from end to 'D') */
    if (aid & 0x200u) {
        size_t plen = strlen(out->path);
        if (plen > 6) {
            char dmg_path[260];
            strcpy(dmg_path, out->path);
            dmg_path[plen - 6] = 'D';
            if (probe_file(exists_cb, user, dmg_path)) {
                strcpy(out->path, dmg_path);
                out->branch = ARC_OBJAID_BRANCH_PORTAL_DAMAGED;
                out->file_exists = 1;
            }
        }
    }

    return ARC_FMT_OK;
}

/* Helper for Scenery (type 4) / Container (type 7) */
static int resolve_scenery_or_container(const arc_mes *table,
                                       const char *root_prefix,
                                       uint32_t aid,
                                       arc_objaid_exists_fn exists_cb,
                                       void *user,
                                       arc_objaid_branch primary_branch,
                                       arc_objaid_branch fallback_branch,
                                       arc_objaid_result *out)
{
    if (!table) {
        out->table_missing = 1;
        return ARC_FMT_ENOENT;
    }

    int num  = (int)((aid >> 19) & 0x1FFu);
    int type = (int)((aid >> 6) & 0x1Fu);
    int msg_idx = 1000 * type + num;

    const arc_mes_entry *e = arc_mes_lookup(table, msg_idx);
    if (e) {
        int rc = resolve_message_entry_path(e->text, e->text_len, root_prefix, exists_cb, user, out->path, sizeof out->path);
        if (rc) {
            out->branch = primary_branch;
            out->key_found = 1;
            out->file_exists = (rc == 1);
            if (out->file_exists || !exists_cb) { return ARC_FMT_OK; }
        }
    }

    /* Fallback: big-endian message index */
    int be_idx = (int)((aid & 0x00FFFF00u) >> 8);
    const arc_mes_entry *be_e = arc_mes_lookup(table, be_idx);
    if (be_e) {
        char be_path[260];
        int rc = resolve_message_entry_path(be_e->text, be_e->text_len, root_prefix, exists_cb, user, be_path, sizeof be_path);
        if (rc == 1) {
            strcpy(out->path, be_path);
            out->branch = fallback_branch;
            out->key_found = 1;
            out->file_exists = 1;
            return ARC_FMT_OK;
        } else if (rc && !out->key_found) {
            strcpy(out->path, be_path);
            out->branch = fallback_branch;
            out->key_found = 1;
        }
    }

    return out->key_found ? ARC_FMT_OK : ARC_FMT_ENOENT;
}

/* Helper for Item (type 6) */
static int resolve_item(const arc_objaid_tables *tables,
                        uint32_t aid,
                        arc_objaid_exists_fn exists_cb,
                        void *user,
                        arc_objaid_result *out)
{
    if (!tables) {
        out->table_missing = 1;
        return ARC_FMT_ENOENT;
    }

    int disposition = (int)((aid >> 12) & 0x3u);
    const arc_mes *table = NULL;
    switch (disposition) {
        case 0: table = tables->item_ground_mes; break;
        case 2: table = tables->item_paper_mes; break;
        case 3: table = tables->item_schematic_mes; break;
        default: table = tables->item_inven_mes; break;
    }
    if (!table) {
        out->table_missing = 1;
        return ARC_FMT_ENOENT;
    }

    int num      = (int)((aid >> 17) & 0x7FFu);
    int subtype  = (int)((aid >> 6) & 0xFu);
    int type     = (int)(aid & 0xFu);
    int msg_idx  = num + (20 * (subtype + (50 * type)));

    if (type == 2 /* ItemTypeArmor */) {
        int coverage = (int)((aid >> 14) & 0x7u);
        if (coverage != 0) {
            msg_idx += 20 * ((5 * coverage) + 10);
        }
    }

    const arc_mes_entry *e = arc_mes_lookup(table, msg_idx);
    if (e) {
        int rc = resolve_message_entry_path(e->text, e->text_len, "art\\item", exists_cb, user, out->path, sizeof out->path);
        if (rc) {
            out->branch = ARC_OBJAID_BRANCH_ITEM_DISPOSITION;
            out->key_found = 1;
            out->file_exists = (rc == 1);
            if (out->file_exists || !exists_cb) { return ARC_FMT_OK; }
        }
    }

    /* Fallback: big-endian index in item_ground.mes */
    if (tables->item_ground_mes) {
        int be_idx = (int)((aid & 0x00FFFF00u) >> 8);
        const arc_mes_entry *be_e = arc_mes_lookup(tables->item_ground_mes, be_idx);
        if (be_e) {
            char be_path[260];
            int rc = resolve_message_entry_path(be_e->text, be_e->text_len, "art\\item", exists_cb, user, be_path, sizeof be_path);
            if (rc == 1) {
                strcpy(out->path, be_path);
                out->branch = ARC_OBJAID_BRANCH_ITEM_BIG_ENDIAN;
                out->key_found = 1;
                out->file_exists = 1;
                return ARC_FMT_OK;
            } else if (rc && !out->key_found) {
                strcpy(out->path, be_path);
                out->branch = ARC_OBJAID_BRANCH_ITEM_BIG_ENDIAN;
                out->key_found = 1;
            }
        }
    }

    return out->key_found ? ARC_FMT_OK : ARC_FMT_ENOENT;
}

/* Helper for EyeCandy (type 14) */
static int resolve_eye_candy(const arc_objaid_tables *tables,
                             uint32_t aid,
                             arc_objaid_exists_fn exists_cb,
                             void *user,
                             arc_objaid_result *out)
{
    if (!tables || !tables->eye_candy_mes) {
        out->table_missing = 1;
        return ARC_FMT_ENOENT;
    }

    int msg_idx = (int)((aid >> 19) & 0x1FFu);
    int type    = (int)((aid >> 6) & 0x3u);
    if (type < 0 || type >= 3) { return ARC_FMT_EINVAL; }

    int found_candidate = 0;
    for (int cand_idx = msg_idx; cand_idx <= 512; cand_idx++) {
        const arc_mes_entry *e = arc_mes_lookup(tables->eye_candy_mes, cand_idx);
        if (!e) { continue; }

        /* Extract token using shared helper (TryNormalizeTileFamilyToken, EditorWorkspace.cs:3822):
         * Tokens containing '/', '\', or '.' are rejected and scan continues to next index (never truncated). */
        char tok[64];
        if (extract_first_token(e->text, e->text_len, tok, sizeof tok) == 0) {
            continue;
        }
        if (strchr(tok, '/') != NULL || strchr(tok, '\\') != NULL || strchr(tok, '.') != NULL) {
            continue;
        }

        int start_type = (cand_idx == msg_idx) ? type : 0;
        for (int c_type = start_type; c_type < 3; c_type++) {
            char path[260];
            snprintf(path, sizeof path, "art\\eye_candy\\%s_%c.art", tok, s_eyeCandyTypeCodes[c_type]);
            if (!found_candidate) {
                strcpy(out->path, path);
                out->branch = ARC_OBJAID_BRANCH_EYE_CANDY_SCAN;
                out->key_found = 1;
                found_candidate = 1;
            }
            if (probe_file(exists_cb, user, path)) {
                strcpy(out->path, path);
                out->branch = ARC_OBJAID_BRANCH_EYE_CANDY_SCAN;
                out->key_found = 1;
                out->file_exists = 1;
                return ARC_FMT_OK;
            }
        }
    }

    return out->key_found ? ARC_FMT_OK : ARC_FMT_ENOENT;
}

int arc_objaid_resolve(const arc_objaid_tables *tables,
                       uint32_t aid,
                       arc_objaid_exists_fn exists_cb,
                       void *user,
                       arc_objaid_result *out)
{
    if (!out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);

    /* ArcNET null sentinel check (EditorWorkspace.cs ~2913-2917, ~4454-4475;
     * EditorMapRenderSprite.cs ~286/345/383): reject aid == 0 immediately. */
    if (aid == 0) {
        return ARC_OBJAID_ENULL;
    }

    arc_objaid_fields fields;
    arc_objaid_decode(aid, &fields);

    out->frame_index = fields.frame_index;
    out->rotation = (fields.type == ARC_OBJAID_TYPE_WALL ||
                     fields.type == ARC_OBJAID_TYPE_CRITTER ||
                     fields.type == ARC_OBJAID_TYPE_PORTAL ||
                     fields.type == ARC_OBJAID_TYPE_SCENERY ||
                     fields.type == ARC_OBJAID_TYPE_MONSTER ||
                     fields.type == ARC_OBJAID_TYPE_UNIQUE_NPC) ? fields.wall_rotation : 0;

    switch (fields.type) {
        case ARC_OBJAID_TYPE_WALL:
            return resolve_wall(tables, aid, exists_cb, user, out);

        case ARC_OBJAID_TYPE_CRITTER:
            return resolve_critter(aid, exists_cb, user, out);

        case ARC_OBJAID_TYPE_PORTAL:
            return resolve_portal(tables, aid, exists_cb, user, out);

        case ARC_OBJAID_TYPE_SCENERY:
            return resolve_scenery_or_container(tables ? tables->scenery_mes : NULL,
                                                "art\\scenery",
                                                aid, exists_cb, user,
                                                ARC_OBJAID_BRANCH_SCENERY_PRIMARY,
                                                ARC_OBJAID_BRANCH_SCENERY_BIG_ENDIAN,
                                                out);

        case ARC_OBJAID_TYPE_INTERFACE: {
            if (!tables || !tables->interface_mes) {
                out->table_missing = 1;
                return ARC_FMT_ENOENT;
            }
            int msg_idx = (int)((aid >> 16) & 0xFFFu);
            const arc_mes_entry *e = arc_mes_lookup(tables->interface_mes, msg_idx);
            if (!e) { return ARC_FMT_ENOENT; }
            int rc = resolve_message_entry_path(e->text, e->text_len, "art\\interface", exists_cb, user, out->path, sizeof out->path);
            if (!rc) { return ARC_FMT_ENOENT; }
            out->branch = ARC_OBJAID_BRANCH_INTERFACE;
            out->key_found = 1;
            out->file_exists = (rc == 1);
            return ARC_FMT_OK;
        }

        case ARC_OBJAID_TYPE_ITEM:
            return resolve_item(tables, aid, exists_cb, user, out);

        case ARC_OBJAID_TYPE_CONTAINER:
            return resolve_scenery_or_container(tables ? tables->container_mes : NULL,
                                                "art\\container",
                                                aid, exists_cb, user,
                                                ARC_OBJAID_BRANCH_CONTAINER_PRIMARY,
                                                ARC_OBJAID_BRANCH_CONTAINER_BIG_ENDIAN,
                                                out);

        case ARC_OBJAID_TYPE_LIGHT: {
            if (!tables || !tables->light_mes) {
                out->table_missing = 1;
                return ARC_FMT_ENOENT;
            }
            int num = (int)((aid >> 19) & 0x1FFu);
            const arc_mes_entry *e = arc_mes_lookup(tables->light_mes, num);
            if (e) {
                int rc = resolve_message_entry_path(e->text, e->text_len, "art\\light", exists_cb, user, out->path, sizeof out->path);
                if (rc) {
                    out->branch = ARC_OBJAID_BRANCH_LIGHT_PRIMARY;
                    out->key_found = 1;
                    out->file_exists = (rc == 1);
                    if (out->file_exists || !exists_cb) { return ARC_FMT_OK; }
                }
            }
            int be_idx = (int)((aid & 0x00FFFF00u) >> 8);
            const arc_mes_entry *be_e = arc_mes_lookup(tables->light_mes, be_idx);
            if (be_e) {
                char be_path[260];
                int rc = resolve_message_entry_path(be_e->text, be_e->text_len, "art\\light", exists_cb, user, be_path, sizeof be_path);
                if (rc == 1) {
                    strcpy(out->path, be_path);
                    out->branch = ARC_OBJAID_BRANCH_LIGHT_BIG_ENDIAN;
                    out->key_found = 1;
                    out->file_exists = 1;
                    return ARC_FMT_OK;
                } else if (rc && !out->key_found) {
                    strcpy(out->path, be_path);
                    out->branch = ARC_OBJAID_BRANCH_LIGHT_BIG_ENDIAN;
                    out->key_found = 1;
                }
            }
            return out->key_found ? ARC_FMT_OK : ARC_FMT_ENOENT;
        }

        case ARC_OBJAID_TYPE_ROOF: {
            arc_objaid_result primary;
            memset(&primary, 0, sizeof primary);
            primary.frame_index = out->frame_index;
            primary.rotation    = out->rotation;

            if (tables && tables->roofname_mes) {
                int num = (int)((aid >> 19) & 0x1FFu);
                const arc_mes_entry *e = arc_mes_lookup(tables->roofname_mes, num);
                if (e) {
                    int rc = resolve_message_entry_path(e->text, e->text_len, "art\\roof", exists_cb, user, primary.path, sizeof primary.path);
                    if (rc) {
                        primary.branch = ARC_OBJAID_BRANCH_ROOF_NAME;
                        primary.key_found = 1;
                        primary.file_exists = (rc == 1);
                        if (primary.file_exists || !exists_cb) {
                            *out = primary;
                            return ARC_FMT_OK;
                        }
                    }
                }
            } else if (!tables || !tables->roofname_mes) {
                primary.table_missing = 1;
            }

            /* Fallback to EyeCandy per ArcNET EditorWorkspace.cs:2939 using temp result */
            arc_objaid_result ec_tmp;
            memset(&ec_tmp, 0, sizeof ec_tmp);
            ec_tmp.frame_index = out->frame_index;
            ec_tmp.rotation    = out->rotation;
            int rc_ec = resolve_eye_candy(tables, aid, exists_cb, user, &ec_tmp);
            if (rc_ec == ARC_FMT_OK && ec_tmp.file_exists) {
                ec_tmp.branch = ARC_OBJAID_BRANCH_ROOF_EYE_CANDY;
                *out = ec_tmp;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }

            /* Keep first primary key and its branch if nothing exists */
            if (primary.key_found) {
                *out = primary;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }

            if (ec_tmp.key_found) {
                ec_tmp.branch = ARC_OBJAID_BRANCH_ROOF_EYE_CANDY;
                *out = ec_tmp;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }

            *out = primary;
            return ARC_FMT_ENOENT;
        }

        case ARC_OBJAID_TYPE_FACADE: {
            if (!tables || !tables->facade_name_mes) {
                out->table_missing = 1;
                return ARC_FMT_ENOENT;
            }
            int number = (int)((aid >> 17) & 0xFFu);
            if (aid & (1u << 27)) { number += 256; }
            const arc_mes_entry *e = arc_mes_lookup(tables->facade_name_mes, number);
            if (!e) { return ARC_FMT_ENOENT; }
            int rc = resolve_message_entry_path(e->text, e->text_len, "art\\facade", exists_cb, user, out->path, sizeof out->path);
            if (!rc) { return ARC_FMT_ENOENT; }
            out->branch = ARC_OBJAID_BRANCH_FACADE;
            out->key_found = 1;
            out->file_exists = (rc == 1);
            return ARC_FMT_OK;
        }

        case ARC_OBJAID_TYPE_MONSTER:
            return resolve_monster(tables, aid, exists_cb, user, out);

        case ARC_OBJAID_TYPE_UNIQUE_NPC:
            return resolve_unique_npc(tables, aid, exists_cb, user, out);

        case ARC_OBJAID_TYPE_EYE_CANDY:
            return resolve_eye_candy(tables, aid, exists_cb, user, out);

        case ARC_OBJAID_TYPE_TILE: {
            /* Zero-prefix candidate chain: Tile -> Alternate Edge -> UniqueNpc -> Critter -> Monster */
            arc_objaid_result primary;
            memset(&primary, 0, sizeof primary);
            primary.frame_index = out->frame_index;
            primary.rotation    = out->rotation;

            arc_objaid_result alt_edge;
            memset(&alt_edge, 0, sizeof alt_edge);
            alt_edge.frame_index = out->frame_index;
            alt_edge.rotation    = out->rotation;

            if (tables && tables->tile_table_loaded) {
                arc_tile_aid tile_aid;
                if (arc_tile_aid_decode(aid, &tile_aid) == ARC_FMT_OK) {
                    char tile_path[260];
                    if (arc_tile_aid_build_key(&tile_aid, arc_tile_table_lookup,
                                               (void *)&tables->tile_table,
                                               tile_path, sizeof tile_path) == ARC_FMT_OK) {
                        strcpy(primary.path, tile_path);
                        primary.branch = ARC_OBJAID_BRANCH_ZERO_TILE;
                        primary.key_found = 1;
                        if (probe_file(exists_cb, user, tile_path)) {
                            primary.file_exists = 1;
                            *out = primary;
                            return ARC_FMT_OK;
                        }
                    }

                    /* If primary doesn't exist, try alternate edge (EditorWorkspace.cs:3360-3376) */
                    char alt_path[260];
                    if (arc_tile_aid_build_fallback_key(&tile_aid, arc_tile_table_lookup,
                                                        (void *)&tables->tile_table,
                                                        ARC_TILE_FALLBACK_ALTERNATE_EDGE,
                                                        alt_path, sizeof alt_path) == ARC_FMT_OK) {
                        /* Skip it if alternate path equals primary path */
                        if (!primary.key_found || !path_norm_eq(primary.path, alt_path)) {
                            strcpy(alt_edge.path, alt_path);
                            alt_edge.branch = ARC_OBJAID_BRANCH_ZERO_TILE;
                            alt_edge.key_found = 1;
                            if (probe_file(exists_cb, user, alt_path)) {
                                alt_edge.file_exists = 1;
                                *out = alt_edge;
                                return ARC_FMT_OK;
                            }
                        }
                    }
                }
            } else if (!tables || !tables->tile_table_loaded) {
                primary.table_missing = 1;
            }

            if (!exists_cb && primary.key_found) {
                *out = primary;
                return ARC_FMT_OK;
            }

            /* Critter-family field decodes for rewritten aid on fallthrough */
            uint32_t crit_frame = (aid >> 14) & 0x1Fu;
            uint32_t crit_rot   = (aid >> 11) & 0x7u;

            /* UniqueNpc fallback (0xD0000000 | aid) using temp result */
            arc_objaid_result unpc_tmp;
            memset(&unpc_tmp, 0, sizeof unpc_tmp);
            unpc_tmp.frame_index = crit_frame;
            unpc_tmp.rotation    = crit_rot;
            if (resolve_unique_npc(tables, 0xD0000000u | aid, exists_cb, user, &unpc_tmp) == ARC_FMT_OK && unpc_tmp.file_exists) {
                unpc_tmp.branch = ARC_OBJAID_BRANCH_ZERO_UNIQUE_NPC;
                *out = unpc_tmp;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }

            /* Critter fallback (0x20000000 | aid) using temp result */
            arc_objaid_result crit_tmp;
            memset(&crit_tmp, 0, sizeof crit_tmp);
            crit_tmp.frame_index = crit_frame;
            crit_tmp.rotation    = crit_rot;
            if (resolve_critter(0x20000000u | aid, exists_cb, user, &crit_tmp) == ARC_FMT_OK && crit_tmp.file_exists) {
                crit_tmp.branch = ARC_OBJAID_BRANCH_ZERO_CRITTER;
                *out = crit_tmp;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }

            /* Monster fallback (0xC0000000 | aid) using temp result */
            arc_objaid_result mon_tmp;
            memset(&mon_tmp, 0, sizeof mon_tmp);
            mon_tmp.frame_index = crit_frame;
            mon_tmp.rotation    = crit_rot;
            if (resolve_monster(tables, 0xC0000000u | aid, exists_cb, user, &mon_tmp) == ARC_FMT_OK && mon_tmp.file_exists) {
                mon_tmp.branch = ARC_OBJAID_BRANCH_ZERO_MONSTER;
                *out = mon_tmp;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }

            /* Keep first primary key and its branch if nothing exists */
            if (primary.key_found) {
                *out = primary;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }
            if (alt_edge.key_found) {
                *out = alt_edge;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }

            if (unpc_tmp.key_found) {
                unpc_tmp.branch = ARC_OBJAID_BRANCH_ZERO_UNIQUE_NPC;
                *out = unpc_tmp;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }
            if (crit_tmp.key_found) {
                crit_tmp.branch = ARC_OBJAID_BRANCH_ZERO_CRITTER;
                *out = crit_tmp;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }
            if (mon_tmp.key_found) {
                mon_tmp.branch = ARC_OBJAID_BRANCH_ZERO_MONSTER;
                *out = mon_tmp;
                out->table_missing = 0;
                return ARC_FMT_OK;
            }

            *out = primary;
            return ARC_FMT_ENOENT;
        }

        default:
            return ARC_FMT_EINVAL;
    }
}
