/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test for arcport-fmt census tilebits (B-097, D-109).
 *
 * Synthetic loose install (invented bytes only, LEGAL §3 clean-room) with:
 *   - art/tile/tilename.mes with synthetic tile names (including case variant and max-length name)
 *   - valid .art file (drt0bse0a.art)
 *   - corrupt .art file (woodbse0a.art)
 *   - 1 sector (0.sec) containing 4096 tiles:
 *       * Tile A: valid AID, existing valid art (drt0bse0a.art) [count = 4088]
 *       * Tile B: valid AID, missing art file                   [count = 1]
 *       * Tile C: valid AID, num1 out of table range            [count = 1]
 *       * Tile D: valid AID, num2 out of table range            [count = 1]
 *       * Tile E: valid AID, both out of table range            [count = 1]
 *       * Tile F: invalid AID (art_type = 1, decode invalid)    [count = 1]
 *       * Tile G: indoor wood -> woodbse0a.art (corrupt ART)    [count = 1]
 *       * Tile H: case variant DRT0 -> DRT0bse0a.art (dedup)    [count = 1]
 *       * Tile I: max-length name (63 chars)                    [count = 1]
 *
 * Asserts exact counts for distinct keys and all tiles, art_parse validation,
 * case-insensitive path dedup, invalid word nibble breakdown & no histogram pollution,
 * missing mes failure, and corrupt .sec failure.
 *
 * Usage: test_tilebits_census <path-to-arcport-fmt> <scratch-dir>
 */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "art/tileaid.h"
#include "fmt/art.h"
#include "fmt/fmt.h"
#include "fmt/sec.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;

static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }

/* Static 1-palette ART file matching fmt_cli / test_artres */
static buf make_valid_art(uint32_t w, uint32_t h, uint32_t data_size)
{
    buf x = {0};
    bu32(&x, ARC_ART_FLAG_STATIC);
    bu32(&x, 8);
    bu32(&x, 8);
    bu32(&x, 1); bu32(&x, 0); bu32(&x, 0); bu32(&x, 0);   /* paletteId */
    bu32(&x, 0); bu32(&x, 1);                             /* actionFrame, frameCount */
    bzeros(&x, 32);
    for (int d = 0; d < 8; d++) { bu32(&x, data_size); } /* 8 populated directions */
    bzeros(&x, 32);
    uint8_t e1[4] = { 0xFF, 0, 0, 0xFF };
    bzeros(&x, 4); bput(&x, e1, 4); bzeros(&x, 1024 - 8);   /* palette block */
    for (int d = 0; d < 8; d++) {                          /* 8 frame headers */
        bu32(&x, w); bu32(&x, h); bu32(&x, data_size); bzeros(&x, 16);
    }
    for (int d = 0; d < 8; d++) {                          /* 8 blobs */
        for (uint32_t i = 0; i < data_size; i++) { bu8(&x, 1); }
    }
    return x;
}

static buf make_sector(const uint32_t tiles[ARC_SEC_TILES])
{
    buf x = {0};
    bu32(&x, 0); /* 0 lights */
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) {
        bu32(&x, tiles[i]);
    }
    bu32(&x, 1); /* roof flag != 0 => roofs absent */
    bi32(&x, ARC_SEC_VER_NO_INFO);
    bi32(&x, 0); /* 0 objects */
    return x;
}

static void write_file(const char *path, const void *data, size_t size)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "cannot write %s\n", path);
        exit(1);
    }
    if (size > 0 && fwrite(data, 1, size, f) != size) {
        fprintf(stderr, "short write %s\n", path);
        exit(1);
    }
    fclose(f);
}

static void test_main_census(const char *tool, const char *root)
{
    char p[2048];
    mkdir(root, 0777);
    snprintf(p, sizeof p, "%s/modules", root);                mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum", root);        mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps", root);   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1", root); mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data", root);                   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art", root);              mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art/tile", root);         mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art/facade", root);       mkdir(p, 0777);

    /* 1. Write tilename.mes with:
     *   - 0: drt0
     *   - 1: grass
     *   - 2: DRT0 (uppercase variant of drt0)
     *   - 3: 63 'a's (max-length tile name: ARC_TILE_NAME_MAX_LEN - 1 = 63)
     *   - 100: dirt
     *   - 200: rug
     *   - 300: wood
     */
    char max_name[64];
    memset(max_name, 'a', 63);
    max_name[63] = '\0';

    char mes_data[2048];
    snprintf(mes_data, sizeof mes_data,
        "{0}{drt0}\n"
        "{1}{grass}\n"
        "{2}{DRT0}\n"
        "{3}{%s}\n"
        "{100}{dirt}\n"
        "{200}{rug}\n"
        "{300}{wood}\n",
        max_name);

    snprintf(p, sizeof p, "%s/data/art/tile/tilename.mes", root);
    write_file(p, mes_data, strlen(mes_data));

    /* 2. Write facadename.mes with:
     *   - 0: wall0
     *   - 1: corrupt_wall
     *   - 2: missing_wall
     */
    const char *facade_mes_data =
        "{0}{wall0}\n"
        "{1}{corrupt_wall}\n"
        "{2}{missing_wall}\n";
    snprintf(p, sizeof p, "%s/data/art/facade/facadename.mes", root);
    write_file(p, facade_mes_data, strlen(facade_mes_data));

    /* 3. Write valid and corrupt ART files */
    buf valid_art = make_valid_art(2, 2, 4);
    snprintf(p, sizeof p, "%s/data/art/tile/drt0bse0a.art", root);
    write_file(p, valid_art.b, valid_art.n);

    /* Fallback target for alternate edge: drt0grass4a.art */
    snprintf(p, sizeof p, "%s/data/art/tile/drt0grass4a.art", root);
    write_file(p, valid_art.b, valid_art.n);

    /* Fallback target for inverse pair: dirtgrass6a.art */
    snprintf(p, sizeof p, "%s/data/art/tile/dirtgrass6a.art", root);
    write_file(p, valid_art.b, valid_art.n);

    /* Valid facade art: art/facade/wall0.art */
    snprintf(p, sizeof p, "%s/data/art/facade/wall0.art", root);
    write_file(p, valid_art.b, valid_art.n);
    free(valid_art.b);

    /* Corrupt tile ART file: art/tile/woodbse0a.art */
    uint8_t corrupt_art[12] = { 0x01, 0, 0, 0, 0x08, 0, 0, 0 };
    snprintf(p, sizeof p, "%s/data/art/tile/woodbse0a.art", root);
    write_file(p, corrupt_art, sizeof corrupt_art);

    /* Corrupt facade ART file: art/facade/corrupt_wall.art */
    snprintf(p, sizeof p, "%s/data/art/facade/corrupt_wall.art", root);
    write_file(p, corrupt_art, sizeof corrupt_art);

    /* 4. Construct 4096 tiles for sector:
     *   - Tile A: 0x000001C0u -> drt0bse0a.art (valid ART exists) [count = 4082]
     *   - Tile ALT: drt0, grass, edge=3, mirrored=1 -> resolves via alternate fallback [count = 1]
     *   - Tile INV: dirt, drt0, edge=1, mirrored=0 -> resolves via inverse fallback [count = 1]
     *   - Tile BASE: grass, drt0, edge=1, mirrored=0 -> resolves via secondary base fallback [count = 1]
     *   - Tile B: dirt, grass, edge=1, mirrored=0 -> missing ART (unresolvable) [count = 1]
     *   - Tile C: num1 = 10 (num1 out of range)                    [count = 1]
     *   - Tile D: num2 = 10 (num2 out of range)                    [count = 1]
     *   - Tile E: num1 = 10, num2 = 10 (both out of range)         [count = 1]
     *   - Tile F: 0x10000000u (art_type = 1, decode invalid)       [count = 1]
     *   - Tile G: indoor wood -> woodbse0a.art (corrupt ART exists)[count = 1]
     *   - Tile H: DRT0bse0a.art (case variant of drt0)             [count = 1]
     *   - Tile I: max-length name tile                             [count = 1]
     *   - Tile J: facade type 11, number=0, frame=10, outdoor (valid art) [count = 1]
     *   - Tile K: facade type 11, number=1, frame=20, indoor (corrupt art) [count = 1]
     *   - Tile L: facade type 11, number=2, frame=30, outdoor (missing art) [count = 1]
     */
    uint32_t tiles[ARC_SEC_TILES] = {0};
    for (size_t i = 0; i < 4082; i++) {
        tiles[i] = 0x000001C0u; /* Tile A */
    }

    /* Tile ALT: num1 = 0 (drt0), num2 = 1 (grass), edge = 3, mirrored = 1 */
    arc_tile_aid aid_alt = {0};
    aid_alt.tile_type = 1; aid_alt.flippable1 = 1; aid_alt.flippable2 = 1;
    aid_alt.num1 = 0; aid_alt.num2 = 1;
    aid_alt.raw_edge = 3; aid_alt.mirrored = 1;
    arc_tile_aid_encode(&aid_alt, &tiles[4082]);

    /* Tile INV: num1 = 0 (dirt, nonflip, order=4), num2 = 1 (grass, flip, order=1), edge = 1, mirrored = 0 */
    arc_tile_aid aid_inv = {0};
    aid_inv.tile_type = 1; aid_inv.flippable1 = 0; aid_inv.flippable2 = 1;
    aid_inv.num1 = 0; /* dirt */
    aid_inv.num2 = 1; /* grass */
    aid_inv.raw_edge = 1; aid_inv.mirrored = 0;
    arc_tile_aid_encode(&aid_inv, &tiles[4083]);

    /* Tile BASE: num1 = 1 (grass, order=1), num2 = 0 (drt0, order=0), edge = 1, mirrored = 0 */
    arc_tile_aid aid_base = {0};
    aid_base.tile_type = 1; aid_base.flippable1 = 1; aid_base.flippable2 = 1;
    aid_base.num1 = 1; aid_base.num2 = 0;
    aid_base.raw_edge = 1; aid_base.mirrored = 0;
    arc_tile_aid_encode(&aid_base, &tiles[4084]);

    /* Tile B: num1 = 2 (DRT0), num2 = 0 (dirt, nonflip), edge = 2, mirrored = 0 */
    arc_tile_aid aid_b = {0};
    aid_b.tile_type = 1; aid_b.flippable1 = 1; aid_b.flippable2 = 0;
    aid_b.num1 = 2; /* DRT0 */
    aid_b.num2 = 0; /* dirt */
    aid_b.raw_edge = 2; aid_b.mirrored = 0;
    arc_tile_aid_encode(&aid_b, &tiles[4085]);

    /* Tile C: num1 = 10, edge = 1 */
    arc_tile_aid aid_c = {0};
    aid_c.tile_type = 1; aid_c.flippable1 = 1; aid_c.flippable2 = 1;
    aid_c.num1 = 10; aid_c.num2 = 0; aid_c.raw_edge = 1;
    arc_tile_aid_encode(&aid_c, &tiles[4086]);

    /* Tile D: num2 = 10, edge = 1 */
    arc_tile_aid aid_d = {0};
    aid_d.tile_type = 1; aid_d.flippable1 = 1; aid_d.flippable2 = 1;
    aid_d.num1 = 0; aid_d.num2 = 10; aid_d.raw_edge = 1;
    arc_tile_aid_encode(&aid_d, &tiles[4087]);

    /* Tile E: num1 = 10, num2 = 10 */
    arc_tile_aid aid_e = {0};
    aid_e.tile_type = 1; aid_e.flippable1 = 1; aid_e.flippable2 = 1;
    aid_e.num1 = 10; aid_e.num2 = 10;
    arc_tile_aid_encode(&aid_e, &tiles[4088]);

    /* Tile F: invalid decode (art_type = 1, bits 0..27 all zero) */
    tiles[4089] = 0x10000000u;

    /* Tile G: indoor wood (num1 = 0) -> woodbse0a.art */
    arc_tile_aid aid_g = {0};
    aid_g.tile_type = 0; aid_g.flippable1 = 0; aid_g.flippable2 = 0;
    aid_g.num1 = 0; aid_g.num2 = 0;
    arc_tile_aid_encode(&aid_g, &tiles[4090]);

    /* Tile H: case variant pointing to DRT0 (num1 = 2, num2 = 2) -> DRT0bse0a.art */
    arc_tile_aid aid_h = {0};
    aid_h.tile_type = 1; aid_h.flippable1 = 1; aid_h.flippable2 = 1;
    aid_h.num1 = 2; aid_h.num2 = 2;
    arc_tile_aid_encode(&aid_h, &tiles[4091]);

    /* Tile I: max-length name (num1 = 3, num2 = 3) */
    arc_tile_aid aid_i = {0};
    aid_i.tile_type = 1; aid_i.flippable1 = 1; aid_i.flippable2 = 1;
    aid_i.num1 = 3; aid_i.num2 = 3;
    arc_tile_aid_encode(&aid_i, &tiles[4092]);

    /* Tile J: facade type 11, number = 0, frame = 10, outdoor (wall0.art exists) */
    arc_facade_aid aid_j = {0};
    aid_j.art_type = ARC_AID_TYPE_FACADE;
    aid_j.facade_number = 0;
    aid_j.frame = 10;
    aid_j.tile_type = 1;
    arc_facade_aid_encode(&aid_j, &tiles[4093]);

    /* Tile K: facade type 11, number = 1, frame = 20, indoor (corrupt_wall.art) */
    arc_facade_aid aid_k = {0};
    aid_k.art_type = ARC_AID_TYPE_FACADE;
    aid_k.facade_number = 1;
    aid_k.frame = 20;
    aid_k.tile_type = 0;
    arc_facade_aid_encode(&aid_k, &tiles[4094]);

    /* Tile L: facade type 11, number = 2, frame = 30, outdoor (missing_wall.art) */
    arc_facade_aid aid_l = {0};
    aid_l.art_type = ARC_AID_TYPE_FACADE;
    aid_l.facade_number = 2;
    aid_l.frame = 30;
    aid_l.tile_type = 1;
    arc_facade_aid_encode(&aid_l, &tiles[4095]);

    /* Write 0.sec */
    buf sec_buf = make_sector(tiles);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1/0.sec", root);
    write_file(p, sec_buf.b, sec_buf.n);
    free(sec_buf.b);

    /* 5. Run tool: arcport-fmt census tilebits <root> */
    char out_file[2048];
    snprintf(out_file, sizeof out_file, "%s/census_tilebits_out.txt", root);

    char cmd[4096];
    snprintf(cmd, sizeof cmd, "\"%s\" census tilebits \"%s\" > \"%s\" 2>&1", tool, root, out_file);

    int sys_rc = system(cmd);
    EXPECT(sys_rc == 0);

    FILE *pipe = fopen(out_file, "r");
    if (!pipe) {
        fprintf(stderr, "cannot open output file %s\n", out_file);
        fails++;
        return;
    }

    char line[1024];
    int seen_sectors = 0;
    int seen_sec_status = 0;
    int seen_type_nibble = 0;
    int seen_invalid_nibble = 0;
    int seen_table = 0;
    int seen_keys_distinct = 0;
    int seen_keys_all_tiles = 0;
    int seen_missing_distinct = 0;
    int seen_missing_all_tiles = 0;
    int seen_art_parse = 0;
    int seen_tile_art_frames = 0;
    int seen_tile_type_hist_unpolluted = 0;
    int seen_facade_table = 0;
    int seen_facade_fields = 0;
    int seen_facade_field_hist = 0;
    int seen_facade_words_distinct = 0;
    int seen_facade_keys_distinct = 0;
    int seen_facade_keys_all_tiles = 0;
    int seen_facade_art_parse = 0;
    int seen_facade_art_frames = 0;
    int seen_type0_missing_classes = 0;
    int seen_type0_fallback_resolved = 0;
    int seen_distinct_paths = 0;
    int seen_resolved_all_tiles = 0;

    while (fgets(line, sizeof line, pipe)) {
        /* Verify clean-room constraint: no path separators '/' or '\\' in output */
        if (strchr(line, '/') != NULL || strchr(line, '\\') != NULL) {
            printf("FAIL: output line contains path separator: %s", line);
            fails++;
        }

        if (strstr(line, "census tilebits: sectors total=1 tiles_total=4096")) {
            seen_sectors = 1;
        }
        if (strstr(line, "census tilebits: sec_status sec_read_fail=0 sec_parse_fail=0 sectors_without_tiles=0")) {
            seen_sec_status = 1;
        }
        if (strstr(line, "census tilebits: type_nibble (nibble=count): (0=4092) (1=1) (11=3)")) {
            seen_type_nibble = 1;
        }
        if (strstr(line, "census tilebits: invalid_nibble nibble=1 count=1 bits:")) {
            seen_invalid_nibble = 1;
        }
        if (strstr(line, "census tilebits: table size=7 outdoor_flip=4 outdoor_nonflip=1 indoor_flip=1 indoor_nonflip=1")) {
            seen_table = 1;
        }
        if (strstr(line, "census tilebits: keys_distinct total=11 key_ok=2 key_missing=8 decode_invalid=1")) {
            seen_keys_distinct = 1;
        }
        if (strstr(line, "census tilebits: keys_all_tiles total=4093 key_ok=4084 key_missing=8 decode_invalid=1")) {
            seen_keys_all_tiles = 1;
        }
        if (strstr(line, "census tilebits: key_missing_distinct num1_oor=1 num2_oor=1 both_oor=1 art_missing=5")) {
            seen_missing_distinct = 1;
        }
        if (strstr(line, "census tilebits: key_missing_all_tiles num1_oor=1 num2_oor=1 both_oor=1 art_missing=5")) {
            seen_missing_all_tiles = 1;
        }
        if (strstr(line, "census tilebits: art_parse distinct_existing=2 art_parse_ok=1 art_parse_fail=1")) {
            seen_art_parse = 1;
        }
        if (strstr(line, "census tilebits: tile_art_frames (frames=count): (8=1)")) {
            seen_tile_art_frames = 1;
        }
        if (strstr(line, "census tilebits: field_hist tile_type (val=count): (0=1) (1=4091)")) {
            seen_tile_type_hist_unpolluted = 1;
        }
        if (strstr(line, "census tilebits: facade_table size=3")) {
            seen_facade_table = 1;
        }
        if (strstr(line, "census tilebits: facade_fields number_distinct=3 number_min=0 number_max=2 frame_min=10 frame_max=30 tile_type_indoor=1 tile_type_outdoor=2")) {
            seen_facade_fields = 1;
        }
        if (strstr(line, "census tilebits: facade_field_hist tile_type (val=count): (0=1) (1=2)")) {
            seen_facade_field_hist = 1;
        }
        if (strstr(line, "census tilebits: facade_words_distinct total=3 ok=2 missing=1")) {
            seen_facade_words_distinct = 1;
        }
        if (strstr(line, "census tilebits: facade_keys_distinct total=3 key_ok=2 key_missing=1")) {
            seen_facade_keys_distinct = 1;
        }
        if (strstr(line, "census tilebits: facade_keys_all_tiles total=3 key_ok=2 key_missing=1")) {
            seen_facade_keys_all_tiles = 1;
        }
        if (strstr(line, "census tilebits: facade_art_parse distinct_existing=2 art_parse_ok=1 art_parse_fail=1")) {
            seen_facade_art_parse = 1;
        }
        if (strstr(line, "census tilebits: facade_art_frames frame_count_min=8 frame_count_max=8 frame_ok=0 frame_oob=1")) {
            seen_facade_art_frames = 1;
        }
        if (strstr(line, "census tilebits: type0_missing_classes transition=6 solid=2 indoor=0 mirrored=1 not_mirrored=7")) {
            seen_type0_missing_classes = 1;
        }
        if (strstr(line, "census tilebits: type0_fallback_resolved distinct_alternate=1 distinct_inverse=1 distinct_base=1 distinct_total=3 tiles_alternate=1 tiles_inverse=1 tiles_base=1 tiles_total=3")) {
            seen_type0_fallback_resolved = 1;
        }
        if (strstr(line, "census tilebits: distinct_paths primary=7 fallback=3")) {
            seen_distinct_paths = 1;
        }
        if (strstr(line, "census tilebits: resolved_all_tiles total=4096 ok=4089 missing=7")) {
            seen_resolved_all_tiles = 1;
        }
    }

    fclose(pipe);

    EXPECT(seen_sectors == 1);
    EXPECT(seen_sec_status == 1);
    EXPECT(seen_type_nibble == 1);
    EXPECT(seen_invalid_nibble == 1);
    EXPECT(seen_table == 1);
    EXPECT(seen_keys_distinct == 1);
    EXPECT(seen_keys_all_tiles == 1);
    EXPECT(seen_missing_distinct == 1);
    EXPECT(seen_missing_all_tiles == 1);
    EXPECT(seen_art_parse == 1);
    EXPECT(seen_tile_art_frames == 1);
    EXPECT(seen_tile_type_hist_unpolluted == 1);
    EXPECT(seen_facade_table == 1);
    EXPECT(seen_facade_fields == 1);
    EXPECT(seen_facade_field_hist == 1);
    EXPECT(seen_facade_words_distinct == 1);
    EXPECT(seen_facade_keys_distinct == 1);
    EXPECT(seen_facade_keys_all_tiles == 1);
    EXPECT(seen_facade_art_parse == 1);
    EXPECT(seen_facade_art_frames == 1);
    EXPECT(seen_type0_missing_classes == 1);
    EXPECT(seen_type0_fallback_resolved == 1);
    EXPECT(seen_distinct_paths == 1);
    EXPECT(seen_resolved_all_tiles == 1);
}

static void test_missing_mes(const char *tool, const char *scratch)
{
    char root[1024];
    snprintf(root, sizeof root, "%s/missing_mes", scratch);
    char p[2048];
    mkdir(root, 0777);
    snprintf(p, sizeof p, "%s/modules", root);                mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum", root);        mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps", root);   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1", root); mkdir(p, 0777);

    /* Write 0.sec so VFS is not completely empty */
    uint32_t tiles[ARC_SEC_TILES] = {0};
    buf sec_buf = make_sector(tiles);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1/0.sec", root);
    write_file(p, sec_buf.b, sec_buf.n);
    free(sec_buf.b);

    char out_file[2048];
    snprintf(out_file, sizeof out_file, "%s/out.txt", root);

    char cmd[4096];
    snprintf(cmd, sizeof cmd, "\"%s\" census tilebits \"%s\" > \"%s\" 2>&1", tool, root, out_file);

    int sys_rc = system(cmd);
    /* Must exit nonzero */
    EXPECT(sys_rc != 0);

    FILE *f = fopen(out_file, "r");
    EXPECT(f != NULL);
    if (f) {
        char out_buf[2048];
        size_t n = fread(out_buf, 1, sizeof(out_buf) - 1, f);
        out_buf[n] = '\0';
        fclose(f);
        EXPECT(strstr(out_buf, "tile name table missing or unreadable") != NULL);
    }
}

static void test_corrupt_sec(const char *tool, const char *scratch)
{
    char root[1024];
    snprintf(root, sizeof root, "%s/corrupt_sec", scratch);
    char p[2048];
    mkdir(root, 0777);
    snprintf(p, sizeof p, "%s/modules", root);                mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum", root);        mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps", root);   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1", root); mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data", root);                   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art", root);              mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art/tile", root);         mkdir(p, 0777);

    /* Write valid tilename.mes and facadename.mes */
    const char *mes_data = "{0}{drt0}\n";
    snprintf(p, sizeof p, "%s/data/art/tile/tilename.mes", root);
    write_file(p, mes_data, strlen(mes_data));

    snprintf(p, sizeof p, "%s/data/art/facade", root);       mkdir(p, 0777);
    const char *facade_mes_data = "{0}{wall0}\n";
    snprintf(p, sizeof p, "%s/data/art/facade/facadename.mes", root);
    write_file(p, facade_mes_data, strlen(facade_mes_data));

    /* Write corrupt 0.sec: truncated header */
    uint8_t corrupt_sec[8] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07 };
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1/0.sec", root);
    write_file(p, corrupt_sec, sizeof corrupt_sec);

    char out_file[2048];
    snprintf(out_file, sizeof out_file, "%s/out.txt", root);

    char cmd[4096];
    snprintf(cmd, sizeof cmd, "\"%s\" census tilebits \"%s\" > \"%s\" 2>&1", tool, root, out_file);

    int sys_rc = system(cmd);
    /* Must exit nonzero */
    EXPECT(sys_rc != 0);

    FILE *f = fopen(out_file, "r");
    EXPECT(f != NULL);
    if (f) {
        char out_buf[2048];
        size_t n = fread(out_buf, 1, sizeof(out_buf) - 1, f);
        out_buf[n] = '\0';
        fclose(f);
        EXPECT(strstr(out_buf, "sec_status sec_read_fail=0 sec_parse_fail=1 sectors_without_tiles=0") != NULL);
        EXPECT(strstr(out_buf, "sector read or parse failures encountered") != NULL);
    }
}

static void test_missing_facadename_mes(const char *tool, const char *scratch)
{
    char root[1024];
    snprintf(root, sizeof root, "%s/missing_facadename_mes", scratch);
    char p[2048];
    mkdir(root, 0777);
    snprintf(p, sizeof p, "%s/modules", root);                mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum", root);        mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps", root);   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1", root); mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data", root);                   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art", root);              mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art/tile", root);         mkdir(p, 0777);

    /* Write tilename.mes so it passes tilename check */
    const char *mes_data = "{0}{drt0}\n";
    snprintf(p, sizeof p, "%s/data/art/tile/tilename.mes", root);
    write_file(p, mes_data, strlen(mes_data));

    /* Write 0.sec */
    uint32_t tiles[ARC_SEC_TILES] = {0};
    buf sec_buf = make_sector(tiles);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1/0.sec", root);
    write_file(p, sec_buf.b, sec_buf.n);
    free(sec_buf.b);

    char out_file[2048];
    snprintf(out_file, sizeof out_file, "%s/out.txt", root);

    char cmd[4096];
    snprintf(cmd, sizeof cmd, "\"%s\" census tilebits \"%s\" > \"%s\" 2>&1", tool, root, out_file);

    int sys_rc = system(cmd);
    EXPECT(sys_rc != 0);

    FILE *f = fopen(out_file, "r");
    EXPECT(f != NULL);
    if (f) {
        char out_buf[2048];
        size_t n = fread(out_buf, 1, sizeof(out_buf) - 1, f);
        out_buf[n] = '\0';
        fclose(f);
        EXPECT(strstr(out_buf, "facade name table missing or unreadable") != NULL);
    }
}

static void test_scan_order_invariance(const char *tool, const char *scratch)
{
    char root1[1024];
    char root2[1024];
    snprintf(root1, sizeof root1, "%s/scan_order1", scratch);
    snprintf(root2, sizeof root2, "%s/scan_order2", scratch);
    mkdir(root1, 0777);
    mkdir(root2, 0777);

    char roots[2][1024];
    snprintf(roots[0], sizeof roots[0], "%s", root1);
    snprintf(roots[1], sizeof roots[1], "%s", root2);

    for (int k = 0; k < 2; k++) {
        const char *r = roots[k];
        char p[2048];
        snprintf(p, sizeof p, "%s/modules", r);                mkdir(p, 0777);
        snprintf(p, sizeof p, "%s/modules/Arcanum", r);        mkdir(p, 0777);
        snprintf(p, sizeof p, "%s/modules/Arcanum/maps", r);   mkdir(p, 0777);
        snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1", r); mkdir(p, 0777);
        snprintf(p, sizeof p, "%s/data", r);                   mkdir(p, 0777);
        snprintf(p, sizeof p, "%s/data/art", r);              mkdir(p, 0777);
        snprintf(p, sizeof p, "%s/data/art/tile", r);         mkdir(p, 0777);
        snprintf(p, sizeof p, "%s/data/art/facade", r);       mkdir(p, 0777);

        /* tilename.mes: 0 -> drt0, 1 -> grass */
        const char *mes_data = "{0}{drt0}\n{1}{grass}\n";
        snprintf(p, sizeof p, "%s/data/art/tile/tilename.mes", r);
        write_file(p, mes_data, strlen(mes_data));

        /* facadename.mes: 0 -> wall0 */
        const char *facade_mes_data = "{0}{wall0}\n";
        snprintf(p, sizeof p, "%s/data/art/facade/facadename.mes", r);
        write_file(p, facade_mes_data, strlen(facade_mes_data));

        /* Valid facade art: art/facade/wall0.art (8 frames) */
        buf valid_art = make_valid_art(2, 2, 4);
        snprintf(p, sizeof p, "%s/data/art/facade/wall0.art", r);
        write_file(p, valid_art.b, valid_art.n);

        /* Target art for Tile 2's alternate edge fallback: drt0grass4a.art */
        snprintf(p, sizeof p, "%s/data/art/tile/drt0grass4a.art", r);
        write_file(p, valid_art.b, valid_art.n);
        free(valid_art.b);
    }

    /* Word 1: num1=0, num2=1, raw_edge=9, mirrored=0 -> edge 9 (code 'e') -> drt0grassea.art (missing)
     * Alternate edge for Word 1: s_tile_edge_mirrored[9] = 9 (same as primary -> ENOENT)
     * Word 1 does not resolve via fallback */
    arc_tile_aid aid1 = {0};
    aid1.tile_type = 1; aid1.flippable1 = 1; aid1.flippable2 = 1;
    aid1.num1 = 0; aid1.num2 = 1;
    aid1.raw_edge = 9; aid1.mirrored = 0;
    uint32_t word1 = 0;
    EXPECT(arc_tile_aid_encode(&aid1, &word1) == ARC_FMT_OK);

    /* Word 2: num1=0, num2=1, raw_edge=3, mirrored=1 -> edge s_tile_edge_mirrored[3] = 9 (code 'e')
     * Primary key for Word 2 is also drt0grassea.art!
     * Alternate edge for Word 2: s_tile_edge_alternate_clear[3] = 3 (code '4') -> drt0grass4a.art (exists!)
     * Word 2 resolves via fallback */
    arc_tile_aid aid2 = {0};
    aid2.tile_type = 1; aid2.flippable1 = 1; aid2.flippable2 = 1;
    aid2.num1 = 0; aid2.num2 = 1;
    aid2.raw_edge = 3; aid2.mirrored = 1;
    uint32_t word2 = 0;
    EXPECT(arc_tile_aid_encode(&aid2, &word2) == ARC_FMT_OK);

    /* Facade words: frame_ok (frame 2 < 8) and frame_oob (frame 10 >= 8) */
    arc_facade_aid fa_ok = {0};
    fa_ok.art_type = ARC_AID_TYPE_FACADE; fa_ok.facade_number = 0; fa_ok.frame = 2; fa_ok.tile_type = 1;
    uint32_t fac_word_ok = 0;
    EXPECT(arc_facade_aid_encode(&fa_ok, &fac_word_ok) == ARC_FMT_OK);

    arc_facade_aid fa_oob = {0};
    fa_oob.art_type = ARC_AID_TYPE_FACADE; fa_oob.facade_number = 0; fa_oob.frame = 10; fa_oob.tile_type = 1;
    uint32_t fac_word_oob = 0;
    EXPECT(arc_facade_aid_encode(&fa_oob, &fac_word_oob) == ARC_FMT_OK);

    /* Sector 1 (install 1): word1, then word2 */
    uint32_t sec1[ARC_SEC_TILES];
    for (size_t i = 0; i < ARC_SEC_TILES; i++) { sec1[i] = word1; }
    sec1[0] = word1;
    sec1[1] = word2;
    sec1[2] = fac_word_ok;
    sec1[3] = fac_word_oob;

    char p[2048];
    buf sbuf1 = make_sector(sec1);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1/0.sec", root1);
    write_file(p, sbuf1.b, sbuf1.n);
    free(sbuf1.b);

    /* Sector 2 (install 2): word2, then word1 (reversed order!) */
    uint32_t sec2[ARC_SEC_TILES];
    for (size_t i = 0; i < ARC_SEC_TILES; i++) { sec2[i] = word1; }
    sec2[0] = word2;
    sec2[1] = word1;
    sec2[2] = fac_word_oob;
    sec2[3] = fac_word_ok;

    buf sbuf2 = make_sector(sec2);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1/0.sec", root2);
    write_file(p, sbuf2.b, sbuf2.n);
    free(sbuf2.b);

    /* Run census tilebits on both installs */
    char out_file1[2048];
    snprintf(out_file1, sizeof out_file1, "%s/out1.txt", scratch);
    char cmd1[4096];
    snprintf(cmd1, sizeof cmd1, "\"%s\" census tilebits \"%s\" > \"%s\" 2>&1", tool, root1, out_file1);
    EXPECT(system(cmd1) == 0);

    char out_file2[2048];
    snprintf(out_file2, sizeof out_file2, "%s/out2.txt", scratch);
    char cmd2[4096];
    snprintf(cmd2, sizeof cmd2, "\"%s\" census tilebits \"%s\" > \"%s\" 2>&1", tool, root2, out_file2);
    EXPECT(system(cmd2) == 0);

    /* Read both outputs */
    FILE *f1 = fopen(out_file1, "rb");
    FILE *f2 = fopen(out_file2, "rb");
    EXPECT(f1 != NULL);
    EXPECT(f2 != NULL);

    char txt1[8192] = {0};
    char txt2[8192] = {0};
    size_t n1 = f1 ? fread(txt1, 1, sizeof(txt1) - 1, f1) : 0;
    size_t n2 = f2 ? fread(txt2, 1, sizeof(txt2) - 1, f2) : 0;
    if (f1) fclose(f1);
    if (f2) fclose(f2);
    txt1[n1] = '\0';
    txt2[n2] = '\0';

    /* Invariant: both scan orders MUST produce byte-for-byte identical output */
    EXPECT(strcmp(txt1, txt2) == 0);

    /* Invariant: tiles_X > 0 implies distinct_X > 0 */
    EXPECT(strstr(txt1, "tiles_alternate=1") != NULL);
    EXPECT(strstr(txt1, "distinct_alternate=1") != NULL);

    /* Distinct missing classes and edges independent of order */
    EXPECT(strstr(txt1, "type0_missing_classes transition=2 solid=0 indoor=0 mirrored=1 not_mirrored=1") != NULL);
    EXPECT(strstr(txt1, "type0_missing_edges (edge=count): (3=1) (9=1)") != NULL);

    /* Facade frame check */
    EXPECT(strstr(txt1, "facade_art_frames frame_count_min=8 frame_count_max=8 frame_ok=1 frame_oob=1") != NULL);

    /* Distinct paths: primary = 1 (both words share drt0grassea.art), fallback = 1 (drt0grass4a.art) */
    EXPECT(strstr(txt1, "distinct_paths primary=1 fallback=1") != NULL);
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: test_tilebits_census <arcport-fmt> <scratch-dir>\n");
        return 2;
    }

    const char *tool = argv[1];
    const char *scratch = argv[2];

    mkdir(scratch, 0777);

    char main_root[1024];
    snprintf(main_root, sizeof main_root, "%s/main_test", scratch);

    test_main_census(tool, main_root);
    test_scan_order_invariance(tool, scratch);
    test_missing_mes(tool, scratch);
    test_missing_facadename_mes(tool, scratch);
    test_corrupt_sec(tool, scratch);

    if (fails > 0) {
        printf("FAILED %d checks\n", fails);
        return 1;
    }
    printf("OK test_tilebits_census passed\n");
    return 0;
}
