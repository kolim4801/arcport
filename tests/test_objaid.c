/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for object ArtID decode, key resolution, and object field handling (B-100, D-115).
 * Synthetic fixtures only (LEGAL §3 clean-room compliant). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/objaid.h"
#include "fmt/fmt.h"
#include "fmt/object.h"
#include "map/objfield.h"
#include "map/proto.h"

static int fails = 0;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- Synthetic In-Memory Map Source ---- */
typedef struct {
    const char *path;
    const char *content;
} synth_file;

typedef struct {
    const synth_file *files;
    size_t count;
} synth_source_ctx;

static int path_match_ci(const char *a, const char *b)
{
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

static int synth_read(void *ctx, const char *path, void **data, size_t *size)
{
    synth_source_ctx *s = (synth_source_ctx *)ctx;
    for (size_t i = 0; i < s->count; i++) {
        if (path_match_ci(s->files[i].path, path)) {
            size_t len = strlen(s->files[i].content);
            char *buf = (char *)malloc(len + 1);
            if (!buf) { return -1; }
            memcpy(buf, s->files[i].content, len + 1);
            *data = buf;
            *size = len;
            return 0;
        }
    }
    *data = NULL;
    *size = 0;
    return -1;
}

static int synth_exists(void *ctx, const char *path)
{
    synth_source_ctx *s = (synth_source_ctx *)ctx;
    for (size_t i = 0; i < s->count; i++) {
        if (path_match_ci(s->files[i].path, path)) {
            return 1;
        }
    }
    return 0;
}

static arc_map_source make_synth_source(synth_source_ctx *s)
{
    arc_map_source src;
    memset(&src, 0, sizeof src);
    src.ctx = s;
    src.read = synth_read;
    src.exists = synth_exists;
    return src;
}

static int mock_read_failing(void *ctx, const char *path, void **data, size_t *size)
{
    (void)ctx; (void)path; (void)data; (void)size;
    return -1;
}

static int mock_resolve_failing(void *ctx, const char *glob, char *out_path, size_t out_cap)
{
    (void)ctx; (void)glob;
    snprintf(out_path, out_cap, "proto\\000100 - Broken.pro");
    return 0; /* found match, so read() is invoked */
}

/* ---- 1. Test ArtID Decode & Encode Per Type ---- */
static void test_artid_decode_encode(void)
{
    /* Scenery (4): number=123, type=2, palette=0 */
    {
        uint32_t raw = (4u << 28) | (123u << 19) | (2u << 6);
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_SCENERY);
        EXPECT(f.scenery_num == 123u);
        EXPECT(f.scenery_type == 2u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Portal (3): num=45, rotation=5, portal_type=1, damaged=1 */
    {
        uint32_t raw = (3u << 28) | (45u << 19) | (5u << 11) | (1u << 10) | 0x200u;
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_PORTAL);
        EXPECT(f.portal_num == 45u);
        EXPECT(f.wall_rotation == 5u);
        EXPECT(f.portal_type == 1u);
        EXPECT(f.portal_damaged == 1u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Wall (1): structure=20, piece=3, rotation=2, variation=1 */
    {
        uint32_t raw = (1u << 28) | (20u << 20) | (3u << 14) | (2u << 11) | (1u << 8);
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_WALL);
        EXPECT(f.wall_structure_index == 20u);
        EXPECT(f.wall_piece == 3u);
        EXPECT(f.wall_rotation == 2u);
        EXPECT(f.wall_variation == 1u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Critter (2): gender=1, body=2, armor=3, shield=1, frame=5, anim=1, weapon=4 */
    {
        uint32_t raw = (2u << 28) | (1u << 27) | (2u << 24) | (3u << 20) | (1u << 19) | (5u << 14) | (1u << 6) | 4u;
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_CRITTER);
        EXPECT(f.critter_gender == 1u);
        EXPECT(f.critter_body_type == 2u);
        EXPECT(f.critter_armor_type == 3u);
        EXPECT(f.critter_shield == 1u);
        EXPECT(f.frame_index == 5u);
        EXPECT(f.critter_animation == 1u);
        EXPECT(f.critter_weapon == 4u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Container (7): number=9, palette=2 */
    {
        uint32_t raw = (7u << 28) | (9u << 19) | (2u << 4);
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_CONTAINER);
        EXPECT(f.scenery_num == 9u);
        EXPECT(f.palette_index == 2u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Item (6): num=55, coverage=1, disposition=2, subtype=3, type=4 */
    {
        uint32_t raw = (6u << 28) | (55u << 17) | (1u << 14) | (2u << 12) | (3u << 6) | 4u;
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_ITEM);
        EXPECT(f.item_num == 55u);
        EXPECT(f.item_armor_coverage == 1u);
        EXPECT(f.item_disposition == 2u);
        EXPECT(f.item_subtype == 3u);
        EXPECT(f.item_type == 4u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Monster (12): species=7, armor=2, frame=3, anim=4, weapon=1 */
    {
        uint32_t raw = (12u << 28) | (7u << 23) | (2u << 20) | (3u << 14) | (4u << 6) | 1u;
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_MONSTER);
        EXPECT(f.monster_species == 7u);
        EXPECT(f.critter_armor_type == 2u);
        EXPECT(f.frame_index == 3u);
        EXPECT(f.critter_animation == 4u);
        EXPECT(f.critter_weapon == 1u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* UniqueNpc (13): number=15, shield=1, frame=2, anim=3, weapon=2 */
    {
        uint32_t raw = (13u << 28) | (15u << 20) | (1u << 19) | (2u << 14) | (3u << 6) | 2u;
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_UNIQUE_NPC);
        EXPECT(f.unique_npc_number == 15u);
        EXPECT(f.critter_shield == 1u);
        EXPECT(f.frame_index == 2u);
        EXPECT(f.art_num == 8);
        EXPECT(f.critter_animation == 3u);
        EXPECT(f.critter_weapon == 2u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* EyeCandy (14): msg_idx=10, frame=4, translucent=1, type=2 */
    {
        uint32_t raw = (14u << 28) | (10u << 19) | (4u << 12) | (1u << 8) | (2u << 6);
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_EYE_CANDY);
        EXPECT(f.eye_candy_msg_idx == 10u);
        EXPECT(f.frame_index == 4u);
        EXPECT(f.eye_candy_translucent == 1u);
        EXPECT(f.eye_candy_type == 2u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Interface (5): art_num=12, frame=7 */
    {
        uint32_t raw = (5u << 28) | (12u << 16) | (7u << 8);
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_INTERFACE);
        EXPECT(f.art_num == 12);
        EXPECT(f.frame_index == 7u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Misc (8): art_num=25, frame=6 */
    {
        uint32_t raw = (8u << 28) | (25u << 19) | (6u << 8);
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_MISC);
        EXPECT(f.art_num == 25);
        EXPECT(f.frame_index == 6u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Light (9): art_num=14, frame=3 */
    {
        uint32_t raw = (9u << 28) | (14u << 19) | (3u << 12);
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_LIGHT);
        EXPECT(f.art_num == 14);
        EXPECT(f.frame_index == 3u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Roof (10): num=18, frame=5, fill=1, fade=1, mirrored=1 */
    {
        uint32_t raw = (10u << 28) | (18u << 19) | (5u << 14) | (1u << 13) | (1u << 12) | 1u;
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_ROOF);
        EXPECT(f.roof_num == 18u);
        EXPECT(f.frame_index == 5u);
        EXPECT(f.roof_fill == 1u);
        EXPECT(f.roof_fade == 1u);
        EXPECT(f.roof_mirrored == 1u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }

    /* Facade (11): facade_num=298 (42 + 256), frame=9 */
    {
        uint32_t raw = (11u << 28) | (1u << 27) | (42u << 17) | (9u << 1);
        arc_objaid_fields f;
        arc_objaid_decode(raw, &f);
        EXPECT(f.type == ARC_OBJAID_TYPE_FACADE);
        EXPECT(f.facade_number == 298u);
        EXPECT(f.facade_frame == 9u);

        uint32_t enc = 0;
        EXPECT(arc_objaid_encode(&f, &enc) == ARC_FMT_OK);
        EXPECT(enc == raw);
    }
}

/* ---- 2. Test Key Resolution with Synthetic Tables ---- */
static void test_key_resolution_tables(void)
{
    static const synth_file files[] = {
        { "art\\scenery\\scenery.mes",         "{100}{art\\scenery\\bench.art}\n{200}{art\\scenery\\table.art}\n" },
        { "art\\portal\\portal.mes",           "{1001}{art\\portal\\door_oak01.art}\n" },
        { "art\\container\\container.mes",     "{50}{art\\container\\chest.art}\n" },
        { "art\\monster\\monster.mes",         "{7}{wolf}\n" },
        { "art\\unique_npc\\unique_npc.mes",   "{5}{king}\n" },
        { "art\\eye_candy\\eye_candy.mes",     "{30}{spark}\n" },
        { "art\\interface\\interface.mes",     "{3}{art\\interface\\icon.art}\n" },
        { "art\\item\\item_ground.mes",        "{42}{art\\item\\potion.art}\n" },
        { "art\\light\\light.mes",             "{12}{art\\light\\torch.art}\n" },
        { "art\\roof\\roofname.mes",           "{8}{art\\roof\\slate.art}\n" },
        { "art\\wall\\structure.mes",          "{1}{BRK  BRK}\n" }
    };

    synth_source_ctx sctx = { files, sizeof files / sizeof files[0] };
    arc_map_source src = make_synth_source(&sctx);

    arc_objaid_tables tables;
    EXPECT(arc_objaid_tables_init(&tables, src) == ARC_FMT_OK);

    /* Test Scenery */
    {
        uint32_t aid = (4u << 28) | (100u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\scenery\\bench.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_SCENERY_PRIMARY);
    }

    /* Test Portal normal */
    {
        uint32_t aid = (3u << 28) | (0u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\portal\\door_oak01.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_PORTAL_UNDAMAGED);
    }

    /* Test Container */
    {
        uint32_t aid = (7u << 28) | (50u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\container\\chest.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_CONTAINER_PRIMARY);
    }

    /* Test Item */
    {
        uint32_t aid = (6u << 28) | (42u << 17);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\item\\potion.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_ITEM_DISPOSITION);
    }

    /* Test Monster */
    {
        uint32_t aid = (12u << 28) | (7u << 23) | (2u << 14);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\monster\\wolf\\wolfUWXAa.art") == 0);
        EXPECT(res.frame_index == 2u);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_MONSTER_PRIMARY);
    }

    /* Test UniqueNpc */
    {
        uint32_t aid = (13u << 28) | (5u << 20);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\unique_npc\\king\\kingXAa.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_UNIQUE_NPC_PRIMARY);
    }

    /* Test Interface */
    {
        uint32_t aid = (5u << 28) | (3u << 16);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\interface\\icon.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_INTERFACE);
    }

    /* Test Light */
    {
        uint32_t aid = (9u << 28) | (12u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\light\\torch.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_LIGHT_PRIMARY);
    }

    /* Test Roof */
    {
        uint32_t aid = (10u << 28) | (8u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\roof\\slate.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_ROOF_NAME);
    }

    /* Test Wall */
    {
        uint32_t aid = (1u << 28) | (1u << 20);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\wall\\BRKbseU0.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_WALL_PRIMARY);
    }

    /* Test EyeCandy */
    {
        uint32_t aid = (14u << 28) | (30u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\eye_candy\\spark_F.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_EYE_CANDY_SCAN);
    }

    arc_objaid_tables_free(&tables);
}

/* ---- 3. Test Fallback and Candidate Chains ---- */
static int file_exists_cb(void *user, const char *path)
{
    (void)user;
    if (path_match_ci(path, "art\\portal\\door_oakD1.art")) return 1;
    if (path_match_ci(path, "art\\wall\\STNtclU0.art")) return 1;
    if (path_match_ci(path, "art\\eye_candy\\cand_B.art")) return 1;
    if (path_match_ci(path, "art\\critter\\HMF\\HMFUWXBa.art")) return 1;
    if (path_match_ci(path, "art\\unique_npc\\king\\kingXBa.art")) return 1;
    if (path_match_ci(path, "art\\tile\\drt0bseea.art")) return 1;
    if (path_match_ci(path, "art\\container\\chest_be.art")) return 1;
    if (path_match_ci(path, "art\\eye_candy\\validtok_F.art")) return 1;
    return 0;
}

static int file_none_cb(void *user, const char *path)
{
    (void)user;
    (void)path;
    return 0;
}

static void test_candidate_and_fallback_chains(void)
{
    static const synth_file files[] = {
        { "art\\scenery\\scenery.mes",         "{100}{art\\scenery\\big_end.art}\n{200}{statue 123 extra}\n" },
        { "art\\container\\container.mes",     "{1000}{art\\container\\chest.art}\n{200}{art\\container\\chest_be.art}\n" },
        { "art\\portal\\portal.mes",           "{1001}{art\\portal\\door_oak01.art}\n" },
        { "art\\wall\\structure.mes",          "{2}{STN  STN}\n" },
        { "art\\eye_candy\\eye_candy.mes",     "{40}{cand}\n{50}{ \t flower }\n{60}{bad/tok}\n{61}{bad\\tok}\n{62}{bad.tok}\n{63}{validtok}\n" },
        { "art\\roof\\roofname.mes",           "{15}{art\\roof\\slate.art}\n" },
        { "art\\tile\\tilename.mes",           "{0}{drt0}\n" },
        { "art\\unique_npc\\unique_npc.mes",   "{5}{ \t  king  }\n" },
        { "art\\monster\\monster.mes",         "{15}{ \t  Ogre  \t }\n" },
    };

    synth_source_ctx sctx = { files, sizeof files / sizeof files[0] };
    arc_map_source src = make_synth_source(&sctx);

    arc_objaid_tables tables;
    EXPECT(arc_objaid_tables_init(&tables, src) == ARC_FMT_OK);

    /* Test null sentinel aid == 0 rejection */
    {
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, 0u, NULL, NULL, &res) == ARC_OBJAID_ENULL);
        EXPECT(res.key_found == 0);
        EXPECT(res.path[0] == '\0');
    }

    /* Test token rule with "name 123" multi-token entry: must never contain whitespace */
    {
        uint32_t aid = (4u << 28) | (200u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\scenery\\statue.art") == 0);
        EXPECT(strchr(res.path, ' ') == NULL);
    }

    /* Big-endian Scenery fallback */
    {
        uint32_t aid = (4u << 28) | (100u << 8);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\scenery\\big_end.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_SCENERY_BIG_ENDIAN);
    }

    /* Portal damage substitution: 'D' at len-6 */
    {
        uint32_t aid = (3u << 28) | (0u << 19) | 0x200u /* damaged */;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, file_exists_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\portal\\door_oakD1.art") == 0);
        EXPECT(res.file_exists == 1);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_PORTAL_DAMAGED);
    }

    /* Wall damage & piece suffix fallback to undamaged */
    {
        /* Structure 2, piece 5 (tcl), damaged (0x400) */
        uint32_t aid = (1u << 28) | (2u << 20) | (5u << 14) | 0x400u;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, file_exists_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\wall\\STNtclU0.art") == 0);
        EXPECT(res.file_exists == 1);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_WALL_UNDAMAGED);
    }

    /* EyeCandy candidate search (finds cand_B.art) */
    {
        uint32_t aid = (14u << 28) | (40u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, file_exists_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\eye_candy\\cand_B.art") == 0);
        EXPECT(res.file_exists == 1);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_EYE_CANDY_SCAN);
    }

    /* ROOF fallback chain:
     * When primary roof file does not exist and eye-candy fallback does exist */
    {
        uint32_t aid = (10u << 28) | (15u << 19);
        arc_objaid_result res;
        /* With file_none_cb, primary roof key is retained, not overwritten by failed eye_candy */
        EXPECT(arc_objaid_resolve(&tables, aid, file_none_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(res.file_exists == 0);
        EXPECT(strcmp(res.path, "art\\roof\\slate.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_ROOF_NAME);
        EXPECT(res.table_missing == 0);
    }

    /* TILE fallback chain:
     * When primary tile key does not exist on disk, primary key is retained */
    {
        uint32_t aid = 0x000001C0u; /* valid tile AID */
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, file_none_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(res.file_exists == 0);
        EXPECT(strcmp(res.path, "art\\tile\\drt0bse0a.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_ZERO_TILE);
        EXPECT(res.table_missing == 0);
    }

    /* Container fallback chain (B-100 fix2, Item 7):
     * - When primary container art file does not exist, but fallback exists */
    {
        /* aid: type=7 (container), type_prop=1 (num=0 -> msg_idx=1000), be_idx=200 */
        uint32_t aid = (7u << 28) | (1u << 6) | (200u << 8);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, file_exists_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(res.file_exists == 1);
        EXPECT(strcmp(res.path, "art\\container\\chest_be.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_CONTAINER_BIG_ENDIAN);
    }

    /* Container without fallback file on disk:
     * When neither primary nor fallback exists, key is found but file_exists = 0 */
    {
        uint32_t aid = (7u << 28) | (1u << 6) | (200u << 8);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, file_none_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(res.file_exists == 0);
        EXPECT(strcmp(res.path, "art\\container\\chest.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_CONTAINER_PRIMARY);
    }

    /* Tile alternate edge probe (B-100 fix2, Item 4):
     * When primary tile key does not exist on disk, probe alternate-edge key */
    {
        /* raw_edge = 3, num1 = 0, num2 = 0, tile_type = 1 (outdoor), flippable1=1, flippable2=1 -> primary edge_code '4', alt edge_code 'e' */
        uint32_t aid = 0x000001C0u | (3u << 12);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, file_exists_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(res.file_exists == 1);
        EXPECT(strcmp(res.path, "art\\tile\\drt0bseea.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_ZERO_TILE);
    }

    /* Zero-prefix fallback chain with non-zero aid: ArtID nibble 0 -> Tile fails -> checks Critter
     * Frame index ((aid >> 14) & 0x1F) and rotation ((aid >> 11) & 0x7) are taken from rewritten aid (Item 4) */
    {
        uint32_t aid = (7u << 14) | (5u << 11) | 0x00000010u;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, file_exists_cb, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\critter\\HMF\\HMFUWXBa.art") == 0);
        EXPECT(res.branch == ARC_OBJAID_BRANCH_ZERO_CRITTER);
        EXPECT(res.frame_index == 7u);
        EXPECT(res.rotation == 5u);
    }

    /* Tokenizing helper leading whitespace (B-100 fix2, Item 5) */
    {
        /* Monster with leading whitespace in monster.mes */
        uint32_t aid_mon = (12u << 28) | (15u << 23);
        arc_objaid_result res_mon;
        EXPECT(arc_objaid_resolve(&tables, aid_mon, NULL, NULL, &res_mon) == ARC_FMT_OK);
        EXPECT(res_mon.key_found == 1);
        EXPECT(strstr(res_mon.path, "art\\monster\\Ogre\\") != NULL);

        /* UniqueNpc with leading whitespace in unique_npc.mes */
        uint32_t aid_npc = (13u << 28) | (5u << 20);
        arc_objaid_result res_npc;
        EXPECT(arc_objaid_resolve(&tables, aid_npc, NULL, NULL, &res_npc) == ARC_FMT_OK);
        EXPECT(res_npc.key_found == 1);
        EXPECT(strstr(res_npc.path, "art\\unique_npc\\king\\") != NULL);

        /* EyeCandy with leading whitespace in eye_candy.mes */
        uint32_t aid_ec = (14u << 28) | (50u << 19);
        arc_objaid_result res_ec;
        EXPECT(arc_objaid_resolve(&tables, aid_ec, NULL, NULL, &res_ec) == ARC_FMT_OK);
        EXPECT(res_ec.key_found == 1);
        EXPECT(strcmp(res_ec.path, "art\\eye_candy\\flower_F.art") == 0);
    }

    /* EyeCandy token rejection (B-100 fix2, Item 5):
     * Tokens containing '/', '\\', or '.' are rejected and scan continues to next index (never truncated) */
    {
        uint32_t aid = (14u << 28) | (60u << 19);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.key_found == 1);
        EXPECT(strcmp(res.path, "art\\eye_candy\\validtok_F.art") == 0);
    }

    /* Embedded rotation for Critter (2), Monster (12), UniqueNpc (13) (B-100 fix2, Item 2) */
    {
        arc_objaid_result res;

        uint32_t crit_aid = (2u << 28) | (5u << 11);
        EXPECT(arc_objaid_resolve(&tables, crit_aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.rotation == 5u);

        uint32_t mon_aid = (12u << 28) | (15u << 23) | (6u << 11);
        EXPECT(arc_objaid_resolve(&tables, mon_aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.rotation == 6u);

        uint32_t npc_aid = (13u << 28) | (5u << 20) | (7u << 11);
        EXPECT(arc_objaid_resolve(&tables, npc_aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(res.rotation == 7u);
    }

    /* Nibble 15 returns ARC_FMT_EINVAL */
    {
        uint32_t aid = (15u << 28) | 0x1234u;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_EINVAL);
    }

    arc_objaid_tables_free(&tables);
}

/* ---- 4. Test Object Field Resolution and Flag Skipping ---- */
static void test_object_field_resolution(void)
{
    arc_obj obj;
    memset(&obj, 0, sizeof obj);
    obj.object_type = ARC_OBJ_TYPE_SCENERY;

    /* Build props:
     * bit 0: CurrentAid (INT32) = 0x4000007Bu (Scenery 123)
     * bit 1: Location (INT64) = (35 << 32) | 20 (tileX=20, tileY=35)
     * bit 2: OffsetX (INT32) = -10
     * bit 3: OffsetY (INT32) = 15
     * bit 8: BlitFlags (INT32) = 2
     * bit 18: ObjectFlags (INT32) = ARC_OBJ_FLAG_FLAT
     * bit 64: SceneryFlags (INT32) = ARC_SCENERY_FLAG_UNDER_ALL
     */
    arc_pro_prop props[7];
    memset(props, 0, sizeof props);

    props[0].bit = ARC_OBJ_FIELD_CURRENT_AID;
    props[0].type = ARC_PRO_WT_INT32;
    props[0].present = 1;
    props[0].v.i32 = (int32_t)0x4000007Bu;

    props[1].bit = ARC_OBJ_FIELD_LOCATION;
    props[1].type = ARC_PRO_WT_INT64;
    props[1].present = 1;
    props[1].v.i64 = ((int64_t)35 << 32) | 20LL;

    props[2].bit = ARC_OBJ_FIELD_OFFSET_X;
    props[2].type = ARC_PRO_WT_INT32;
    props[2].present = 1;
    props[2].v.i32 = -10;

    props[3].bit = ARC_OBJ_FIELD_OFFSET_Y;
    props[3].type = ARC_PRO_WT_INT32;
    props[3].present = 1;
    props[3].v.i32 = 15;

    props[4].bit = ARC_OBJ_FIELD_BLIT_FLAGS;
    props[4].type = ARC_PRO_WT_INT32;
    props[4].present = 1;
    props[4].v.i32 = 2;

    props[5].bit = ARC_OBJ_FIELD_OBJECT_FLAGS;
    props[5].type = ARC_PRO_WT_INT32;
    props[5].present = 1;
    props[5].v.i32 = (int32_t)ARC_OBJ_FLAG_FLAT;

    props[6].bit = ARC_OBJ_FIELD_SCENERY_FLAGS;
    props[6].type = ARC_PRO_WT_INT32;
    props[6].present = 1;
    props[6].v.i32 = (int32_t)ARC_SCENERY_FLAG_UNDER_ALL;

    memcpy(obj.props, props, sizeof(props));
    obj.prop_count = 7;

    arc_map_obj_fields fields;
    EXPECT(arc_map_resolve_obj_fields(NULL, &obj, NULL, 0, &fields) == ARC_FMT_OK);

    EXPECT(fields.object_type == ARC_OBJ_TYPE_SCENERY);
    EXPECT(fields.aid == 0x4000007Bu);
    EXPECT(fields.aid_resolved == 1);
    EXPECT(fields.tile_x == 20);
    EXPECT(fields.tile_y == 35);
    EXPECT(fields.location_present == 1);
    EXPECT(fields.offset_x == -10);
    EXPECT(fields.offset_y == 15);
    EXPECT(fields.blit_flags == 2u);
    EXPECT((fields.object_flags & ARC_OBJ_FLAG_FLAT) != 0);
    EXPECT((fields.scenery_flags & ARC_SCENERY_FLAG_UNDER_ALL) != 0);
    EXPECT(fields.is_not_drawn == 0);

    /* Test not-drawn flags */
    uint32_t not_drawn_flags[] = {
        ARC_OBJ_FLAG_DESTROYED,
        ARC_OBJ_FLAG_OFF,
        ARC_OBJ_FLAG_DONT_DRAW,
        ARC_OBJ_FLAG_INVISIBLE,
        ARC_OBJ_FLAG_INVENTORY
    };
    for (size_t i = 0; i < sizeof(not_drawn_flags)/sizeof(not_drawn_flags[0]); i++) {
        obj.props[5].v.i32 = (int32_t)not_drawn_flags[i];
        EXPECT(arc_map_resolve_obj_fields(NULL, &obj, NULL, 0, &fields) == ARC_FMT_OK);
        EXPECT(fields.is_not_drawn != 0);
    }

    /* Test fallback to Aid (bit 23) when CurrentAid (bit 0) is unset */
    obj.props[0].present = 0; /* CurrentAid absent */
    obj.props[4].bit = ARC_OBJ_FIELD_AID;
    obj.props[4].v.i32 = (int32_t)0x40000088u; /* Aid fallback */
    obj.props[5].v.i32 = 0;
    EXPECT(arc_map_resolve_obj_fields(NULL, &obj, NULL, 0, &fields) == ARC_FMT_OK);
    EXPECT(fields.aid == 0x40000088u);
    EXPECT(fields.aid_resolved == 1);
    EXPECT(fields.is_not_drawn == 0);

    /* Injected proto resolve failure test (B-100 fix3, Item 4):
     * Verify that an I/O error or resolve error from the proto registry returns
     * a nonzero error code rather than treating it as "field absent". */
    {
        arc_map_source bad_src;
        memset(&bad_src, 0, sizeof bad_src);
        bad_src.resolve = mock_resolve_failing;
        bad_src.read = mock_read_failing;
        arc_proto_registry *bad_reg = arc_proto_registry_new(bad_src, NULL, NULL);
        EXPECT(bad_reg != NULL);

        arc_obj bad_obj;
        memset(&bad_obj, 0, sizeof bad_obj);
        bad_obj.object_type = ARC_OBJ_TYPE_SCENERY;
        bad_obj.proto_id.oid_type = 1; /* A-type proto reference */
        bad_obj.proto_id.raw[8] = 100; /* proto number 100 at raw offset 0x08 */
        bad_obj.prop_count = 0; /* No inline properties; requires proto */

        arc_map_obj_fields err_fields;
        int err_rc = arc_map_resolve_obj_fields(bad_reg, &bad_obj, NULL, 0, &err_fields);
        EXPECT(err_rc != 0);
        EXPECT(err_rc == ARC_FMT_EIO);

        arc_proto_registry_free(bad_reg);
    }
}

/* ---- 5. Test ArtID Round-Trip for All Nibbles 0..14 (B-100 fix3, Items 2 & 3) ---- */
static void test_artid_roundtrip_all_nibbles(void)
{
    /* Representative AIDs for every nibble 0..14.
     * Types 1, 2, 3, 4, 7, 12, 13 carry rotation in bits 11..13 (wall_rotation);
     * all use nonzero rotation (5).
     * Type 5 (Interface) uses message index >= 256 (350). */
    uint32_t sample_aids[15] = {
        /* 0: TILE */
        (0u << 28) | 0x00012345u,
        /* 1: WALL (rotation=5) */
        (1u << 28) | (20u << 20) | (3u << 14) | (5u << 11) | (2u << 8) | (1u << 4),
        /* 2: CRITTER (rotation=5) */
        (2u << 28) | (1u << 27) | (2u << 24) | (3u << 20) | (1u << 19) | (4u << 14) | (5u << 11) | (3u << 6) | (2u << 4) | 1u,
        /* 3: PORTAL (rotation=5) */
        (3u << 28) | (45u << 19) | (2u << 14) | (5u << 11) | (1u << 10) | (1u << 4),
        /* 4: SCENERY (rotation=5) */
        (4u << 28) | (120u << 19) | (3u << 14) | (5u << 11) | (2u << 6) | (1u << 4),
        /* 5: INTERFACE (art_num=350 >= 256) */
        (5u << 28) | (350u << 16) | (7u << 8) | (2u << 4),
        /* 6: ITEM */
        (6u << 28) | (55u << 17) | (1u << 14) | (2u << 12) | (3u << 6) | (1u << 4) | 4u,
        /* 7: CONTAINER (rotation=5) */
        (7u << 28) | (15u << 19) | (1u << 14) | (5u << 11) | (1u << 6) | (2u << 4),
        /* 8: MISC */
        (8u << 28) | (25u << 19) | (6u << 8) | (1u << 4),
        /* 9: LIGHT */
        (9u << 28) | (14u << 19) | (3u << 12),
        /* 10: ROOF */
        (10u << 28) | (18u << 19) | (5u << 14) | (1u << 13) | (1u << 12) | (2u << 4) | 1u,
        /* 11: FACADE (facade_number=298 >= 256) */
        (11u << 28) | (1u << 27) | (42u << 17) | (9u << 1),
        /* 12: MONSTER (rotation=5) */
        (12u << 28) | (7u << 23) | (2u << 20) | (1u << 19) | (3u << 14) | (5u << 11) | (4u << 6) | (1u << 4) | 1u,
        /* 13: UNIQUE_NPC (rotation=5) */
        (13u << 28) | (15u << 20) | (1u << 19) | (2u << 14) | (5u << 11) | (3u << 6) | (2u << 4) | 2u,
        /* 14: EYE_CANDY */
        (14u << 28) | (10u << 19) | (4u << 12) | (1u << 8) | (2u << 6)
    };

    for (int t = 0; t <= 14; t++) {
        uint32_t aid = sample_aids[t];
        arc_objaid_fields f;
        arc_objaid_decode(aid, &f);
        EXPECT(f.type == (uint8_t)t);

        /* Verify nonzero rotation bits for types that carry rotation */
        if (t == 1 || t == 2 || t == 3 || t == 4 || t == 7 || t == 12 || t == 13) {
            EXPECT(f.wall_rotation == 5u);
        }
        /* Verify 12-bit art_num for Interface */
        if (t == 5) {
            EXPECT(f.art_num == 350);
        }

        uint32_t enc = 0;
        int rc = arc_objaid_encode(&f, &enc);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(enc == aid);
    }
}

static int anim_fb_exists_cb(void *user, const char *path)
{
    const char * const *allow = (const char * const *)user;
    for (int i = 0; allow && allow[i]; i++) {
        if (path_match_ci(path, allow[i])) return 1;
    }
    return 0;
}

static void test_critter_monster_unpc_anim_fallbacks(void)
{
    static const synth_file files[] = {
        { "art\\unique_npc\\king\\king.mes", "" },
        { "art\\unique_npc\\unique_npc.mes", "{5}{king}\n" },
        { "art\\monster\\monster.mes", "{15}{Ogre}\n" },
    };
    synth_source_ctx sctx = { files, sizeof files / sizeof files[0] };
    arc_map_source src = make_synth_source(&sctx);
    arc_objaid_tables tables;
    EXPECT(arc_objaid_tables_init(&tables, src) == ARC_FMT_OK);

    /* Armed walk (anim=1, weapon=4 'E') -> weapon 'A' */
    {
        const char *allow[] = { "art\\critter\\HMM\\HMMV1XAb.art", NULL };
        uint32_t aid = (2u << 28) | (1u << 27) | (1u << 20) | (1u << 6) | 4u;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\critter\\HMM\\HMMV1XAb.art"));
    }
    /* Unarmed attack (anim=20 'u', weapon=0 'A') -> weapon 'B' */
    {
        const char *allow[] = { "art\\critter\\HMM\\HMMV1XBu.art", NULL };
        uint32_t aid = (2u << 28) | (1u << 27) | (1u << 20) | (20u << 6) | 0u;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\critter\\HMM\\HMMV1XBu.art"));
    }
    /* Unarmed kick (anim=21 'v', weapon=1 'B') missing -> 'u' */
    {
        const char *allow[] = { "art\\critter\\HMM\\HMMV1XBu.art", NULL };
        uint32_t aid = (2u << 28) | (1u << 27) | (1u << 20) | (21u << 6) | 1u;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\critter\\HMM\\HMMV1XBu.art"));
    }
    /* Half-Ogre PM (4) -> PC (6) and null exists_cb keeps primary key */
    {
        const char *allow[] = { "art\\critter\\HGX\\HGXPCXAa.art", NULL };
        uint32_t aid = (2u << 28) | (1u << 27) | (3u << 24) | (4u << 20);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(path_match_ci(res.path, "art\\critter\\HGX\\HGXPMXAa.art"));
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\critter\\HGX\\HGXPCXAa.art"));
    }
    /* Half-Ogre RB (5) -> LA (2) and V1 (1) */
    {
        const char *allow_la[] = { "art\\critter\\HGM\\HGMLAXAa.art", NULL };
        const char *allow_v1[] = { "art\\critter\\HGM\\HGMV1XAa.art", NULL };
        uint32_t aid = (2u << 28) | (1u << 27) | (3u << 24) | (5u << 20);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow_la, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\critter\\HGM\\HGMLAXAa.art"));
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow_v1, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\critter\\HGM\\HGMV1XAa.art"));
    }
    /* Non-human female -> HMF; exists_cb == NULL keeps primary GHF */
    {
        const char *allow[] = { "art\\critter\\HMF\\HMFV1XAa.art", NULL };
        uint32_t aid = (2u << 28) | (0u << 27) | (2u << 24) | (1u << 20);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, NULL, NULL, &res) == ARC_FMT_OK);
        EXPECT(path_match_ci(res.path, "art\\critter\\GHF\\GHFV1XAa.art"));
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\critter\\HMF\\HMFV1XAa.art"));
    }
    /* Monster Run (6) -> Walk (1) */
    {
        const char *allow[] = { "art\\monster\\Ogre\\OgreUWXAb.art", NULL };
        uint32_t aid = (12u << 28) | (15u << 23) | (6u << 6);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\monster\\Ogre\\OgreUWXAb.art"));
    }
    /* UniqueNpc Crit Death (17) -> Death (7) */
    {
        const char *allow[] = { "art\\unique_npc\\king\\kingXAh.art", NULL };
        uint32_t aid = (13u << 28) | (5u << 20) | (17u << 6);
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\unique_npc\\king\\kingXAh.art"));
    }
    /* Half-Ogre armed idle (weapon=6 'G', anim=0) falls back to unarmed A/B */
    {
        const char *allow[] = { "art\\critter\\HGM\\HGMUWXAa.art", NULL };
        uint32_t aid = (2u << 28) | (1u << 27) | (3u << 24) | 6u;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\critter\\HGM\\HGMUWXAa.art"));
    }
    /* Monster armed idle (weapon=6 'G', anim=0) falls back to unarmed A/B */
    {
        const char *allow[] = { "art\\monster\\Ogre\\OgreUWXAa.art", NULL };
        uint32_t aid = (12u << 28) | (15u << 23) | 6u;
        arc_objaid_result res;
        EXPECT(arc_objaid_resolve(&tables, aid, anim_fb_exists_cb, (void *)allow, &res) == ARC_FMT_OK);
        EXPECT(res.file_exists == 1);
        EXPECT(path_match_ci(res.path, "art\\monster\\Ogre\\OgreUWXAa.art"));
    }

    arc_objaid_tables_free(&tables);
}

int main(void)
{
    printf("test_objaid: starting tests\n");

    test_artid_decode_encode();
    test_key_resolution_tables();
    test_candidate_and_fallback_chains();
    test_object_field_resolution();
    test_artid_roundtrip_all_nibbles();
    test_critter_monster_unpc_anim_fallbacks();

    if (fails == 0) {
        printf("test_objaid: all tests passed\n");
        return 0;
    } else {
        printf("test_objaid: %d failures\n", fails);
        return 1;
    }
}
