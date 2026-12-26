/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for tile ArtID decoding, encoding, and key generation (B-097, D-109).
 *
 * Covers:
 *   - Round trip of fields (decode -> encode, encode -> decode)
 *   - Out-of-range rejection & validity checks
 *   - Key building with a synthetic name table (including ArcNET worked examples)
 *   - Inverted outdoor transitions and indoor single-base formatting
 *   - arc_tile_table_init_from_mes and lookup
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/tileaid.h"
#include "fmt/fmt.h"
#include "fmt/mes.h"

static int fails = 0;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void test_roundtrip(void)
{
    /* Test several synthetic ArtIDs */
    uint32_t raw_values[] = {
        0x00000000u,
        0x000001C0u,
        0x000121C1u,
        0x0001C980u,
        0x00012000u,
        0x03FFFFFFu, /* all valid tile bits set (bits 0..27) */
        0x01555555u,
        0x02AAAAAAu
    };

    for (size_t i = 0; i < sizeof(raw_values)/sizeof(raw_values[0]); i++) {
        uint32_t raw = raw_values[i];
        arc_tile_aid aid;
        EXPECT(arc_tile_aid_decode(raw, &aid) == ARC_FMT_OK);
        EXPECT(arc_tile_aid_is_valid(&aid) == 1);

        uint32_t reencoded = 0;
        EXPECT(arc_tile_aid_encode(&aid, &reencoded) == ARC_FMT_OK);
        EXPECT(reencoded == raw);
    }
}

static void test_out_of_range_rejection(void)
{
    arc_tile_aid aid;

    /* Non-zero art_type (bits 28..31 != 0) */
    EXPECT(arc_tile_aid_decode(0x10000000u, &aid) == ARC_FMT_ERANGE);
    EXPECT(aid.art_type == 1);
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);

    uint32_t raw = 0;
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);

    /* Valid decode, then mutate fields out of range */
    EXPECT(arc_tile_aid_decode(0, &aid) == ARC_FMT_OK);
    EXPECT(arc_tile_aid_is_valid(&aid) == 1);

    aid.num1 = 64;
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.num1 = 0;

    aid.num2 = 64;
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.num2 = 0;

    aid.raw_edge = 16;
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.raw_edge = 0;

    aid.raw_frame = 8;
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.raw_frame = 0;

    aid.tile_type = 2;
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.tile_type = 0;

    aid.flippable1 = 2;
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.flippable1 = 0;

    aid.flippable2 = 2;
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.flippable2 = 0;

    aid.mirrored = 2;
    EXPECT(arc_tile_aid_is_valid(&aid) == 0);
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.mirrored = 0;

    /* NULL checks */
    EXPECT(arc_tile_aid_decode(0, NULL) == ARC_FMT_EINVAL);
    EXPECT(arc_tile_aid_encode(NULL, &raw) == ARC_FMT_EINVAL);
    EXPECT(arc_tile_aid_encode(&aid, NULL) == ARC_FMT_EINVAL);
    EXPECT(arc_tile_aid_is_valid(NULL) == 0);
}

/* Custom mock lookup function for synthetic testing */
static int mock_lookup(void *user, uint8_t tile_type, uint8_t flippable, uint8_t num, arc_tile_name_info *out)
{
    (void)user;
    if (tile_type == 1) {
        /* Outdoor */
        if (flippable == 1) {
            if (num == 0) { out->name = "drt0";  out->order = 0; return ARC_FMT_OK; }
            if (num == 1) { out->name = "grass"; out->order = 1; return ARC_FMT_OK; }
            if (num == 2) { out->name = "dirt";  out->order = 2; return ARC_FMT_OK; }
        } else {
            if (num == 0) { out->name = "stone"; out->order = 3; return ARC_FMT_OK; }
            if (num == 1) { out->name = "rock";  out->order = 4; return ARC_FMT_OK; }
        }
    } else {
        /* Indoor */
        if (flippable == 1) {
            if (num == 0) { out->name = "tile";  out->order = -1; return ARC_FMT_OK; }
        } else {
            if (num == 0) { out->name = "rug";   out->order = -1; return ARC_FMT_OK; }
            if (num == 1) { out->name = "stair"; out->order = -1; return ARC_FMT_OK; }
        }
    }
    return ARC_FMT_ENOENT;
}

static void test_key_building_with_lookup(void)
{
    char buf[128];

    /* ArcNET Worked Example 1: 0x000001C0u
     *   tile_type = 1 (outdoor), flippable1 = 1, flippable2 = 1, num1 = 0 (drt0), num2 = 0 (drt0), edge = 0, frame = 0
     *   Expected: "art\\tile\\drt0bse0a.art" */
    EXPECT(arc_tile_build_key_from_raw(0x000001C0u, mock_lookup, NULL, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\tile\\drt0bse0a.art") == 0);

    /* ArcNET Worked Example 2: 0x000121C1u
     *   num1 = 0 (drt0, order 0), num2 = 1 (grass, order 1), raw_edge = 2, mirrored = 1 -> effective edge = 2 ('b'), raw_frame = 0 ('a')
     *   order1 < order2 -> "art\\tile\\drt0grassba.art" */
    EXPECT(arc_tile_build_key_from_raw(0x000121C1u, mock_lookup, NULL, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\tile\\drt0grassba.art") == 0);

    /* Reverse order transition test:
     *   num1 = 1 (grass, order 1), num2 = 0 (drt0, order 0), raw_edge = 2, mirrored = 0 -> edge = 2 ('b')
     *   order1 > order2 -> inverted: names swapped (drt0, grass), inverted edge = 15 - 2 = 13 ('c')
     *   Expected: "art\\tile\\drt0grassca.art" */
    arc_tile_aid aid_rev = {0};
    aid_rev.tile_type = 1;
    aid_rev.flippable1 = 1;
    aid_rev.flippable2 = 1;
    aid_rev.num1 = 1;
    aid_rev.num2 = 0;
    aid_rev.raw_edge = 2;
    aid_rev.raw_frame = 0;
    EXPECT(arc_tile_aid_build_key(&aid_rev, mock_lookup, NULL, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\tile\\drt0grassca.art") == 0);

    /* ArcNET Worked Example 4 (Indoor single base format): 0x00012000u
     *   tile_type = 0 (indoor), num1 = 0 (rug), num2 = 1 (stair), raw_edge = 2, mirrored = 0 -> edge = 2 ('b')
     *   indoor order is -1 -> single base format with name1
     *   Expected: "art\\tile\\rugbseba.art" */
    EXPECT(arc_tile_build_key_from_raw(0x00012000u, mock_lookup, NULL, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\tile\\rugbseba.art") == 0);

    /* Edge 0 special case (100% secondary base):
     *   num1 = 1 (grass), num2 = 2 (dirt), edge = 0
     *   Expected: "art\\tile\\dirtbse0a.art" */
    arc_tile_aid aid_edge0 = {0};
    aid_edge0.tile_type = 1;
    aid_edge0.flippable1 = 1;
    aid_edge0.flippable2 = 1;
    aid_edge0.num1 = 1;
    aid_edge0.num2 = 2;
    aid_edge0.raw_edge = 0;
    aid_edge0.raw_frame = 0;
    EXPECT(arc_tile_aid_build_key(&aid_edge0, mock_lookup, NULL, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\tile\\dirtbse0a.art") == 0);

    /* Edge 15 special case (100% primary base):
     *   num1 = 1 (grass), num2 = 2 (dirt), edge = 15 ('0')
     *   Expected: "art\\tile\\grassbse0a.art" */
    arc_tile_aid aid_edge15 = {0};
    aid_edge15.tile_type = 1;
    aid_edge15.flippable1 = 1;
    aid_edge15.flippable2 = 1;
    aid_edge15.num1 = 1;
    aid_edge15.num2 = 2;
    aid_edge15.raw_edge = 15;
    aid_edge15.raw_frame = 0;
    EXPECT(arc_tile_aid_build_key(&aid_edge15, mock_lookup, NULL, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\tile\\grassbse0a.art") == 0);

    /* Lookup failure (num out of range) */
    arc_tile_aid aid_oor = {0};
    aid_oor.tile_type = 1;
    aid_oor.flippable1 = 1;
    aid_oor.flippable2 = 1;
    aid_oor.num1 = 50; /* not in mock */
    aid_oor.num2 = 0;
    EXPECT(arc_tile_aid_build_key(&aid_oor, mock_lookup, NULL, buf, sizeof buf) == ARC_FMT_ENOENT);

    /* Buffer capacity too small */
    EXPECT(arc_tile_aid_build_key(&aid_edge0, mock_lookup, NULL, buf, 10) == ARC_FMT_EINVAL);
}

static void test_table_init_from_mes(void)
{
    /* Construct synthetic MES file content matching tilename.mes conventions:
     *   0..99: outdoor flippable
     *   100..199: outdoor non-flippable
     *   200..299: indoor flippable
     *   300..399: indoor non-flippable */
    const char *mes_text =
        "// Synthetic tilename.mes\n"
        "{0}{drt0 // dirt base 0}\n"
        "{1}{grass}\n"
        "{2}{dirt}\n"
        "{100}{dirt / duplicate name in non-flippable}\n"
        "{101}{stone}\n"
        "{200}{rug}\n"
        "{300}{wood}\n"
        "{301}{stair}\n"
        "{500}{ignored_index}\n";

    int err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_text, strlen(mes_text), &err);
    EXPECT(mes != NULL);
    EXPECT(err == ARC_FMT_OK);

    arc_tile_table table;
    EXPECT(arc_tile_table_init_from_mes(&table, mes) == ARC_FMT_OK);
    arc_mes_free(mes);

    EXPECT(table.outdoor_flippable_count == 3);
    EXPECT(strcmp(table.outdoor_flippable[0].name, "drt0") == 0);
    EXPECT(table.outdoor_flippable[0].order == 0);
    EXPECT(strcmp(table.outdoor_flippable[1].name, "grass") == 0);
    EXPECT(table.outdoor_flippable[1].order == 1);
    EXPECT(strcmp(table.outdoor_flippable[2].name, "dirt") == 0);
    EXPECT(table.outdoor_flippable[2].order == 2);

    EXPECT(table.outdoor_nonflippable_count == 2);
    /* "dirt" at index 100 was already in outdoor_flippable (order 2), so it inherits order 2 */
    EXPECT(strcmp(table.outdoor_nonflippable[0].name, "dirt") == 0);
    EXPECT(table.outdoor_nonflippable[0].order == 2);
    /* "stone" at index 101 is new: order = outdoor_flippable_count (3) + 1 = 4 */
    EXPECT(strcmp(table.outdoor_nonflippable[1].name, "stone") == 0);
    EXPECT(table.outdoor_nonflippable[1].order == 4);

    EXPECT(table.indoor_flippable_count == 1);
    EXPECT(strcmp(table.indoor_flippable[0].name, "rug") == 0);
    EXPECT(table.indoor_flippable[0].order == -1);

    EXPECT(table.indoor_nonflippable_count == 2);
    EXPECT(strcmp(table.indoor_nonflippable[0].name, "wood") == 0);
    EXPECT(table.indoor_nonflippable[0].order == -1);
    EXPECT(strcmp(table.indoor_nonflippable[1].name, "stair") == 0);
    EXPECT(table.indoor_nonflippable[1].order == -1);

    /* Test lookup using arc_tile_table_lookup */
    arc_tile_name_info info;
    EXPECT(arc_tile_table_lookup(&table, 1, 1, 0, &info) == ARC_FMT_OK);
    EXPECT(strcmp(info.name, "drt0") == 0);
    EXPECT(info.order == 0);

    EXPECT(arc_tile_table_lookup(&table, 1, 0, 1, &info) == ARC_FMT_OK);
    EXPECT(strcmp(info.name, "stone") == 0);
    EXPECT(info.order == 4);

    EXPECT(arc_tile_table_lookup(&table, 0, 0, 0, &info) == ARC_FMT_OK);
    EXPECT(strcmp(info.name, "wood") == 0);
    EXPECT(info.order == -1);

    /* Out of range */
    EXPECT(arc_tile_table_lookup(&table, 1, 1, 10, &info) == ARC_FMT_ENOENT);
    EXPECT(arc_tile_table_lookup(&table, 0, 1, 5, &info) == ARC_FMT_ENOENT);

    /* Build key with table */
    char buf[ARC_TILE_PATH_MAX_LEN];
    EXPECT(arc_tile_build_key_from_raw(0x000001C0u, arc_tile_table_lookup, &table, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\tile\\drt0bse0a.art") == 0);
}

static void test_large_bank_mes_ordering_and_inheritance(void)
{
    /* Synthetic MES with >64 entries in bank 0 (0..99) */
    char mes_text[8192];
    size_t pos = 0;
    for (int i = 0; i < 75; i++) {
        if (i == 68) {
            pos += snprintf(mes_text + pos, sizeof(mes_text) - pos, "{%d}{shared_name}\n", i);
        } else {
            pos += snprintf(mes_text + pos, sizeof(mes_text) - pos, "{%d}{tile_%02d}\n", i, i);
        }
    }
    /* Bank 1 entries */
    pos += snprintf(mes_text + pos, sizeof(mes_text) - pos, "{100}{shared_name}\n");
    pos += snprintf(mes_text + pos, sizeof(mes_text) - pos, "{101}{unique_nonflip}\n");

    int mes_err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_text, strlen(mes_text), &mes_err);
    EXPECT(mes != NULL);

    arc_tile_table table;
    EXPECT(arc_tile_table_init_from_mes(&table, mes) == ARC_FMT_OK);
    arc_mes_free(mes);

    /* Verify untruncated count (75 > 64) */
    EXPECT(table.outdoor_flippable_count == 75);
    EXPECT(table.outdoor_nonflippable_count == 2);

    /* Entry 68 has order 68 */
    EXPECT(table.outdoor_flippable[68].order == 68);

    /* Bank 1 entry 0 ("shared_name") inherits order from outdoor_flippable entry 68 */
    EXPECT(strcmp(table.outdoor_nonflippable[0].name, "shared_name") == 0);
    EXPECT(table.outdoor_nonflippable[0].order == 68);

    /* Bank 1 entry 1 ("unique_nonflip") gets outdoor_flippable_count + 1 = 75 + 1 = 76 */
    EXPECT(strcmp(table.outdoor_nonflippable[1].name, "unique_nonflip") == 0);
    EXPECT(table.outdoor_nonflippable[1].order == 76);

    /* Addressing tests: 6-bit addressing allows 0..63; >=64 is unaddressable */
    arc_tile_name_info info;
    EXPECT(arc_tile_table_lookup(&table, 1, 1, 63, &info) == ARC_FMT_OK);
    EXPECT(arc_tile_table_lookup(&table, 1, 1, 64, &info) == ARC_FMT_ENOENT);
    EXPECT(arc_tile_table_lookup(&table, 1, 1, 68, &info) == ARC_FMT_ENOENT);
}

static int mock_max_len_lookup(void *user,
                               uint8_t tile_type,
                               uint8_t flippable,
                               uint8_t num,
                               arc_tile_name_info *out)
{
    (void)user; (void)tile_type; (void)flippable; (void)num;
    static char max_name1[ARC_TILE_NAME_MAX_LEN];
    static char max_name2[ARC_TILE_NAME_MAX_LEN];
    memset(max_name1, 'a', ARC_TILE_NAME_MAX_LEN - 1);
    max_name1[ARC_TILE_NAME_MAX_LEN - 1] = '\0';
    memset(max_name2, 'b', ARC_TILE_NAME_MAX_LEN - 1);
    max_name2[ARC_TILE_NAME_MAX_LEN - 1] = '\0';
    if (num == 0) {
        out->name = max_name1;
        out->order = 1;
    } else {
        out->name = max_name2;
        out->order = 2;
    }
    return ARC_FMT_OK;
}

static void test_max_length_name(void)
{
    arc_tile_aid aid = {0};
    aid.tile_type = 1;
    aid.flippable1 = 1;
    aid.flippable2 = 1;
    aid.num1 = 0;
    aid.num2 = 1;
    aid.raw_edge = 1; /* transition so both names are used: %s%s%c%c.art */

    char key_buf[ARC_TILE_PATH_MAX_LEN];
    int rc = arc_tile_aid_build_key(&aid, mock_max_len_lookup, NULL, key_buf, sizeof key_buf);
    EXPECT(rc == ARC_FMT_OK);

    /* Length: "art\\tile\\" (9) + 63 + 63 + "6" (1) + "a" (1) + ".art" (4) = 141 chars */
    EXPECT(strlen(key_buf) == 141);
    EXPECT(strncmp(key_buf, "art\\tile\\", 9) == 0);
    EXPECT(strcmp(key_buf + strlen(key_buf) - 4, ".art") == 0);
}

static void test_facade_roundtrip(void)
{
    uint32_t raw_values[] = {
        0xB0000000u,
        0xB0A61000u,
        0xB3C81801u,
        0xB5C2080Bu,
        0xBFFFFFFFu, /* all bits set for facade type 11 */
        0xBAAAAAAAu,
        0xB5555555u
    };

    for (size_t i = 0; i < sizeof(raw_values)/sizeof(raw_values[0]); i++) {
        uint32_t raw = raw_values[i];
        arc_facade_aid aid;
        EXPECT(arc_facade_aid_decode(raw, &aid) == ARC_FMT_OK);
        EXPECT(aid.art_type == ARC_AID_TYPE_FACADE);
        EXPECT(arc_facade_aid_is_valid(&aid) == 1);

        uint32_t reencoded = 0;
        EXPECT(arc_facade_aid_encode(&aid, &reencoded) == ARC_FMT_OK);
        EXPECT(reencoded == raw);
    }

    /* Test explicit known decode values from ArcNET:
     * 0xB0A61000u -> number 83, frame 0, art_type 11 */
    arc_facade_aid aid;
    EXPECT(arc_facade_aid_decode(0xB0A61000u, &aid) == ARC_FMT_OK);
    EXPECT(aid.art_type == 11);
    EXPECT(aid.facade_number == 83);
    EXPECT(aid.frame == 0);

    /* 0xB3C81801u -> number 228, frame 0, walkable 1 */
    EXPECT(arc_facade_aid_decode(0xB3C81801u, &aid) == ARC_FMT_OK);
    EXPECT(aid.art_type == 11);
    EXPECT(aid.facade_number == 228);
    EXPECT(aid.frame == 0);
    EXPECT(aid.walkable == 1);

    /* 0xB5C2080Bu -> frame 5 ((0x80B >> 1) & 0x3FF == 5), walkable 1 */
    EXPECT(arc_facade_aid_decode(0xB5C2080Bu, &aid) == ARC_FMT_OK);
    EXPECT(aid.art_type == 11);
    EXPECT(aid.frame == 5);
    EXPECT(aid.walkable == 1);
}

static void test_facade_out_of_range_rejection(void)
{
    arc_facade_aid aid;

    /* Non-11 art_type */
    EXPECT(arc_facade_aid_decode(0x00000000u, &aid) == ARC_FMT_ERANGE);
    EXPECT(arc_facade_aid_decode(0xA0000000u, &aid) == ARC_FMT_ERANGE);
    EXPECT(arc_facade_aid_decode(0xC0000000u, &aid) == ARC_FMT_ERANGE);
    EXPECT(arc_facade_aid_decode(0, NULL) == ARC_FMT_EINVAL);

    /* Valid decode, then mutate fields out of range */
    EXPECT(arc_facade_aid_decode(0xB0000000u, &aid) == ARC_FMT_OK);
    EXPECT(arc_facade_aid_is_valid(&aid) == 1);

    uint32_t raw = 0;
    aid.facade_number = 512;
    EXPECT(arc_facade_aid_is_valid(&aid) == 0);
    EXPECT(arc_facade_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.facade_number = 0;

    aid.frame = 1024;
    EXPECT(arc_facade_aid_is_valid(&aid) == 0);
    EXPECT(arc_facade_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.frame = 0;

    aid.tile_type = 2;
    EXPECT(arc_facade_aid_is_valid(&aid) == 0);
    EXPECT(arc_facade_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.tile_type = 0;

    aid.walkable = 2;
    EXPECT(arc_facade_aid_is_valid(&aid) == 0);
    EXPECT(arc_facade_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.walkable = 0;

    aid.tag = 64;
    EXPECT(arc_facade_aid_is_valid(&aid) == 0);
    EXPECT(arc_facade_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.tag = 0;

    aid.bit26 = 2;
    EXPECT(arc_facade_aid_is_valid(&aid) == 0);
    EXPECT(arc_facade_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.bit26 = 0;

    aid.art_type = 10;
    EXPECT(arc_facade_aid_is_valid(&aid) == 0);
    EXPECT(arc_facade_aid_encode(&aid, &raw) == ARC_FMT_ERANGE);
    aid.art_type = 11;

    EXPECT(arc_facade_aid_encode(NULL, &raw) == ARC_FMT_EINVAL);
    EXPECT(arc_facade_aid_encode(&aid, NULL) == ARC_FMT_EINVAL);
}

static void test_facade_table_and_keys(void)
{
    const char mes_content[] =
        "{83}{BlackRootInteriorFloor}\r\n"
        "{228}{Tulla Pad}\r\n"
        "{10}{Rug.art}\r\n"
        "{20}{  Spaces  }\r\n"
        "{83}{DuplicateIgnored}\r\n";

    int mes_err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_content, sizeof(mes_content) - 1, &mes_err);
    EXPECT(mes != NULL);

    arc_facade_table table;
    EXPECT(arc_facade_table_init_from_mes(&table, mes) == ARC_FMT_OK);
    arc_mes_free(mes);

    EXPECT(table.count == 4);

    arc_facade_name_info info = {0};
    EXPECT(arc_facade_table_lookup(&table, 83, &info) == ARC_FMT_OK);
    EXPECT(strcmp(info.name, "BlackRootInteriorFloor") == 0);

    EXPECT(arc_facade_table_lookup(&table, 228, &info) == ARC_FMT_OK);
    EXPECT(strcmp(info.name, "Tulla Pad") == 0);

    EXPECT(arc_facade_table_lookup(&table, 10, &info) == ARC_FMT_OK);
    EXPECT(strcmp(info.name, "Rug") == 0);

    EXPECT(arc_facade_table_lookup(&table, 20, &info) == ARC_FMT_OK);
    EXPECT(strcmp(info.name, "Spaces") == 0);

    EXPECT(arc_facade_table_lookup(&table, 999, &info) == ARC_FMT_ENOENT);

    /* Test canonical facade key building */
    char buf[ARC_FACADE_PATH_MAX_LEN];
    EXPECT(arc_facade_build_key_from_raw(0xB0A61000u, arc_facade_table_lookup, &table, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\facade\\BlackRootInteriorFloor.art") == 0);

    EXPECT(arc_facade_build_key_from_raw(0xB3C81801u, arc_facade_table_lookup, &table, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\facade\\Tulla Pad.art") == 0);

    /* Missing index */
    EXPECT(arc_facade_build_key_from_raw(0xB0000000u, arc_facade_table_lookup, &table, buf, sizeof buf) == ARC_FMT_ENOENT);

    /* Buffer capacity too small */
    EXPECT(arc_facade_build_key_from_raw(0xB0A61000u, arc_facade_table_lookup, &table, buf, 10) == ARC_FMT_EINVAL);

    /* Test facwalk key building */
    EXPECT(arc_facade_build_facwalk_key_from_raw(0xB0A61000u, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\facade\\facwalk.53") == 0);

    EXPECT(arc_facade_build_facwalk_key_from_raw(0xB3C81801u, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\facade\\facwalk.E4") == 0);

    /* Number >= 256 */
    arc_facade_aid aid256 = {0};
    aid256.art_type = 11;
    aid256.facade_number = 256;
    EXPECT(arc_facade_aid_build_facwalk_key(&aid256, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\facade\\facwalk.100") == 0);
}

static int mock_max_len_facade_lookup(void *user, uint16_t facade_number, arc_facade_name_info *out)
{
    (void)user;
    (void)facade_number;
    static char max_name[ARC_FACADE_NAME_MAX_LEN];
    memset(max_name, 'f', ARC_FACADE_NAME_MAX_LEN - 1);
    max_name[ARC_FACADE_NAME_MAX_LEN - 1] = '\0';
    out->name = max_name;
    return ARC_FMT_OK;
}

static void test_facade_max_length_name(void)
{
    arc_facade_aid aid = {0};
    aid.art_type = 11;
    aid.facade_number = 1;

    char key_buf[ARC_FACADE_PATH_MAX_LEN];
    int rc = arc_facade_aid_build_key(&aid, mock_max_len_facade_lookup, NULL, key_buf, sizeof key_buf);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(strlen(key_buf) == 11 + 63 + 4); /* "art\\facade\\" (11) + 63 + ".art" (4) = 78 */
    EXPECT(strncmp(key_buf, "art\\facade\\", 11) == 0);
    EXPECT(strcmp(key_buf + strlen(key_buf) - 4, ".art") == 0);

    /* Capacity too small */
    EXPECT(arc_facade_aid_build_key(&aid, mock_max_len_facade_lookup, NULL, key_buf, 78) == ARC_FMT_EINVAL);
}

static void test_tile_resolve_key_dispatch(void)
{
    /* Set up tile table with synthetic mes */
    const char tile_mes[] =
        "{0}{dirt}\r\n"
        "{1}{grass}\r\n";
    int mes_err = 0;
    arc_mes *mes_t = arc_mes_parse((const uint8_t *)tile_mes, sizeof(tile_mes) - 1, &mes_err);
    EXPECT(mes_t != NULL);
    arc_tile_table tile_tbl;
    EXPECT(arc_tile_table_init_from_mes(&tile_tbl, mes_t) == ARC_FMT_OK);
    arc_mes_free(mes_t);

    /* Set up facade table with synthetic mes */
    const char fac_mes[] =
        "{83}{BlackRootInteriorFloor}\r\n";
    arc_mes *mes_f = arc_mes_parse((const uint8_t *)fac_mes, sizeof(fac_mes) - 1, &mes_err);
    EXPECT(mes_f != NULL);
    arc_facade_table fac_tbl;
    EXPECT(arc_facade_table_init_from_mes(&fac_tbl, mes_f) == ARC_FMT_OK);
    arc_mes_free(mes_f);

    uint32_t frame_out = 999;
    arc_tile_tables tables = {
        .tile_table = &tile_tbl,
        .facade_table = &fac_tbl,
        .frame_out = &frame_out
    };

    char buf[256];

    /* 1. Dispatch type 0 (tile) */
    /* raw: dirt (0), grass (1), edge 1, frame 3 -> frame = 3 */
    arc_tile_aid tile_aid = {0};
    tile_aid.tile_type = 1;
    tile_aid.flippable1 = 1;
    tile_aid.flippable2 = 1;
    tile_aid.num1 = 0;
    tile_aid.num2 = 1;
    tile_aid.raw_edge = 1;
    tile_aid.raw_frame = 3;
    uint32_t tile_raw = 0;
    EXPECT(arc_tile_aid_encode(&tile_aid, &tile_raw) == ARC_FMT_OK);

    frame_out = 999;
    int rc = arc_tile_resolve_key(tile_raw, &tables, buf, sizeof buf);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(frame_out == 0);
    EXPECT(strcmp(buf, "art\\tile\\dirtgrass6d.art") == 0);

    uint32_t direct_frame = 999;
    rc = arc_tile_resolve_key_ex(tile_raw, &tables, buf, sizeof buf, &direct_frame);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(direct_frame == 0);

    /* 2. Dispatch type 11 (facade) */
    /* 0xB0A61000u: facade_number = 83, frame = 0 */
    frame_out = 999;
    rc = arc_tile_resolve_key(0xB0A61000u, &tables, buf, sizeof buf);
    EXPECT(rc == 0); /* frame 0 returned */
    EXPECT(frame_out == 0);
    EXPECT(strcmp(buf, "art\\facade\\BlackRootInteriorFloor.art") == 0);

    /* Facade with frame != 0 */
    arc_facade_aid fac_aid = {0};
    fac_aid.art_type = 11;
    fac_aid.facade_number = 83;
    fac_aid.frame = 17;
    uint32_t fac_raw = 0;
    EXPECT(arc_facade_aid_encode(&fac_aid, &fac_raw) == ARC_FMT_OK);

    frame_out = 999;
    rc = arc_tile_resolve_key(fac_raw, &tables, buf, sizeof buf);
    EXPECT(rc == 17); /* returns frame index 17 */
    EXPECT(frame_out == 17);
    EXPECT(strcmp(buf, "art\\facade\\BlackRootInteriorFloor.art") == 0);

    /* 3. Dispatch type other than 0 and 11 -> ARC_FMT_EINVAL */
    EXPECT(arc_tile_resolve_key(0x10000000u, &tables, buf, sizeof buf) == ARC_FMT_EINVAL);
    EXPECT(arc_tile_resolve_key(0x20000000u, &tables, buf, sizeof buf) == ARC_FMT_EINVAL);
    EXPECT(arc_tile_resolve_key(0xA0000000u, &tables, buf, sizeof buf) == ARC_FMT_EINVAL);
    EXPECT(arc_tile_resolve_key(0xC0000000u, &tables, buf, sizeof buf) == ARC_FMT_EINVAL);

    /* 4. Invalid arguments */
    EXPECT(arc_tile_resolve_key(tile_raw, NULL, buf, sizeof buf) == ARC_FMT_EINVAL);
    EXPECT(arc_tile_resolve_key(tile_raw, &tables, NULL, sizeof buf) == ARC_FMT_EINVAL);
    EXPECT(arc_tile_resolve_key(tile_raw, &tables, buf, 0) == ARC_FMT_EINVAL);

    /* arc_tile_resolve_key_ex */
    uint32_t ex_frame = 999;
    rc = arc_tile_resolve_key_ex(fac_raw, &tables, buf, sizeof buf, &ex_frame);
    EXPECT(rc == 17);
    EXPECT(ex_frame == 17);
}

static void test_key_rule_fixes_and_fallback(void)
{
    /* Alternate edge decoding checks */
    arc_tile_aid aid = {0};
    aid.raw_edge = 2;
    aid.mirrored = 1;
    /* Mirrored raw_edge 2:
     * Standard decode uses s_tile_edge_mirrored[2] = 2.
     * Alternate decode uses s_tile_edge_alternate_clear[2] = 8. */
    EXPECT(arc_tile_aid_decoded_edge_ex(&aid, 0) == 2);
    EXPECT(arc_tile_aid_decoded_edge_ex(&aid, 1) == 8);

    /* Non-mirrored raw_edge 3:
     * Standard decode uses raw_edge = 3.
     * Alternate decode uses s_tile_edge_mirrored[3] = 9. */
    aid.raw_edge = 3;
    aid.mirrored = 0;
    EXPECT(arc_tile_aid_decoded_edge_ex(&aid, 0) == 3);
    EXPECT(arc_tile_aid_decoded_edge_ex(&aid, 1) == 9);

    /* Key generation with synthetic lookup */
    const char mes_text[] =
        "{0}{dirt}\r\n"
        "{1}{grass}\r\n";
    int err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_text, sizeof(mes_text) - 1, &err);
    EXPECT(mes != NULL);
    arc_tile_table table;
    EXPECT(arc_tile_table_init_from_mes(&table, mes) == ARC_FMT_OK);
    arc_mes_free(mes);

    aid.tile_type = 1;
    aid.flippable1 = 1;
    aid.flippable2 = 1;
    aid.num1 = 0; /* dirt, order 0 */
    aid.num2 = 1; /* grass, order 1 */
    aid.raw_edge = 2;
    aid.raw_frame = 0;
    aid.mirrored = 1;

    char buf[ARC_TILE_PATH_MAX_LEN];
    /* Primary key: mirrored raw_edge 2 -> edge 2 ('b') */
    EXPECT(arc_tile_aid_build_key(&aid, arc_tile_table_lookup, &table, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(strcmp(buf, "art\\tile\\dirtgrassba.art") == 0);

    /* Fallback ALTERNATE_EDGE: mirrored raw_edge 2 -> alternate edge 8 ('7') */
    char alt_buf[ARC_TILE_PATH_MAX_LEN];
    EXPECT(arc_tile_aid_build_fallback_key(&aid, arc_tile_table_lookup, &table,
                                           ARC_TILE_FALLBACK_ALTERNATE_EDGE,
                                           alt_buf, sizeof alt_buf) == ARC_FMT_OK);
    EXPECT(strcmp(alt_buf, "art\\tile\\dirtgrass7a.art") == 0);

    /* Fallback INVERSE_PAIR: swap to grassdirt with 15 - edge = 13 ('c') */
    char inv_buf[ARC_TILE_PATH_MAX_LEN];
    EXPECT(arc_tile_aid_build_fallback_key(&aid, arc_tile_table_lookup, &table,
                                           ARC_TILE_FALLBACK_INVERSE_PAIR,
                                           inv_buf, sizeof inv_buf) == ARC_FMT_OK);
    EXPECT(strcmp(inv_buf, "art\\tile\\grassdirtca.art") == 0);

    /* Fallback BASE_NAME1: primary base dirtbseba.art */
    char bse1_buf[ARC_TILE_PATH_MAX_LEN];
    EXPECT(arc_tile_aid_build_fallback_key(&aid, arc_tile_table_lookup, &table,
                                           ARC_TILE_FALLBACK_BASE_NAME1,
                                           bse1_buf, sizeof bse1_buf) == ARC_FMT_OK);
    EXPECT(strcmp(bse1_buf, "art\\tile\\dirtbseba.art") == 0);

    /* Fallback BASE_NAME2: secondary base grassbse0a.art */
    char bse2_buf[ARC_TILE_PATH_MAX_LEN];
    EXPECT(arc_tile_aid_build_fallback_key(&aid, arc_tile_table_lookup, &table,
                                           ARC_TILE_FALLBACK_BASE_NAME2,
                                           bse2_buf, sizeof bse2_buf) == ARC_FMT_OK);
    EXPECT(strcmp(bse2_buf, "art\\tile\\grassbse0a.art") == 0);

    /* Solid tile: requesting inverse pair should fail with ENOENT */
    aid.raw_edge = 15;
    EXPECT(arc_tile_aid_build_fallback_key(&aid, arc_tile_table_lookup, &table,
                                           ARC_TILE_FALLBACK_INVERSE_PAIR,
                                           inv_buf, sizeof inv_buf) == ARC_FMT_ENOENT);
}

static void test_key_builder_branch_reporting(void)
{
    /* Setup mes table:
     *   0: dirt
     *   1: grass
     *   2: dirt  (same stem as 0, but different index in flippable)
     *   100: sand (nonflippable index 0)
     *   101: dirt (nonflippable index 1, same stem as 0)
     *   200: rug  (indoor flippable 0)
     */
    const char mes_text[] =
        "{0}{dirt}\r\n"
        "{1}{grass}\r\n"
        "{2}{dirt}\r\n"
        "{100}{sand}\r\n"
        "{101}{dirt}\r\n"
        "{200}{rug}\r\n";
    int err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)mes_text, sizeof(mes_text) - 1, &err);
    EXPECT(mes != NULL);
    arc_tile_table table;
    EXPECT(arc_tile_table_init_from_mes(&table, mes) == ARC_FMT_OK);
    arc_mes_free(mes);

    arc_tile_aid aid = {0};
    aid.tile_type = 1;
    aid.raw_frame = 0;
    aid.mirrored = 0;
    char buf[ARC_TILE_PATH_MAX_LEN];
    arc_tile_key_branch branch = ARC_TILE_KEY_BRANCH_UNKNOWN;

    /* 1. flippable1 != flippable2 with num1 == num2 and edge 1..14 -> transition */
    aid.flippable1 = 1; /* flippable bank: num1=0 -> "dirt" */
    aid.flippable2 = 0; /* nonflippable bank: num2=0 -> "sand" */
    aid.num1 = 0;
    aid.num2 = 0;
    aid.raw_edge = 5;
    branch = ARC_TILE_KEY_BRANCH_UNKNOWN;
    EXPECT(arc_tile_aid_build_key_ex(&aid, arc_tile_table_lookup, &table, 0, &branch, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(branch == ARC_TILE_KEY_BRANCH_TRANSITION);

    /* 2. Different indices with the same stem -> solid (ARC_TILE_KEY_BRANCH_SOLID_SAME_STEM) */
    aid.flippable1 = 1; /* flippable bank: num1=0 -> "dirt" */
    aid.flippable2 = 1; /* flippable bank: num2=2 -> "dirt" */
    aid.num1 = 0;
    aid.num2 = 2;
    aid.raw_edge = 5;
    branch = ARC_TILE_KEY_BRANCH_UNKNOWN;
    EXPECT(arc_tile_aid_build_key_ex(&aid, arc_tile_table_lookup, &table, 0, &branch, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(branch == ARC_TILE_KEY_BRANCH_SOLID_SAME_STEM);
    EXPECT(strcmp(buf, "art\\tile\\dirtbse9a.art") == 0);

    /* 3. Different bank indices with the same stem -> solid */
    aid.flippable1 = 1; /* flippable bank: num1=0 -> "dirt" */
    aid.flippable2 = 0; /* nonflippable bank: num2=1 -> "dirt" */
    aid.num1 = 0;
    aid.num2 = 1;
    aid.raw_edge = 7;
    branch = ARC_TILE_KEY_BRANCH_UNKNOWN;
    EXPECT(arc_tile_aid_build_key_ex(&aid, arc_tile_table_lookup, &table, 0, &branch, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(branch == ARC_TILE_KEY_BRANCH_SOLID_SAME_STEM);
    EXPECT(strcmp(buf, "art\\tile\\dirtbse3a.art") == 0);

    /* 4. Edge 15 -> SOLID_EDGE15 */
    aid.num1 = 0;
    aid.num2 = 1; /* grass */
    aid.raw_edge = 15;
    branch = ARC_TILE_KEY_BRANCH_UNKNOWN;
    EXPECT(arc_tile_aid_build_key_ex(&aid, arc_tile_table_lookup, &table, 0, &branch, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(branch == ARC_TILE_KEY_BRANCH_SOLID_EDGE15);

    /* 5. Edge 0 -> SOLID_EDGE0 */
    aid.flippable1 = 1; /* dirt */
    aid.flippable2 = 0; /* sand */
    aid.num1 = 0;
    aid.num2 = 0;
    aid.raw_edge = 0;
    branch = ARC_TILE_KEY_BRANCH_UNKNOWN;
    EXPECT(arc_tile_aid_build_key_ex(&aid, arc_tile_table_lookup, &table, 0, &branch, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(branch == ARC_TILE_KEY_BRANCH_SOLID_EDGE0);

    /* 6. Indoor tile -> INDOOR_BASE */
    aid.tile_type = 0;
    aid.flippable1 = 1;
    aid.flippable2 = 1;
    aid.num1 = 0; /* rug */
    aid.num2 = 0;
    aid.raw_edge = 5;
    branch = ARC_TILE_KEY_BRANCH_UNKNOWN;
    EXPECT(arc_tile_aid_build_key_ex(&aid, arc_tile_table_lookup, &table, 0, &branch, buf, sizeof buf) == ARC_FMT_OK);
    EXPECT(branch == ARC_TILE_KEY_BRANCH_INDOOR_BASE);
}

int main(void)
{
    test_roundtrip();
    test_out_of_range_rejection();
    test_key_building_with_lookup();
    test_table_init_from_mes();
    test_large_bank_mes_ordering_and_inheritance();
    test_max_length_name();
    test_facade_roundtrip();
    test_facade_out_of_range_rejection();
    test_facade_table_and_keys();
    test_facade_max_length_name();
    test_tile_resolve_key_dispatch();
    test_key_rule_fixes_and_fallback();
    test_key_builder_branch_reporting();

    if (fails > 0) {
        printf("FAILED %d checks\n", fails);
        return 1;
    }
    printf("OK all tileaid tests passed\n");
    return 0;
}
