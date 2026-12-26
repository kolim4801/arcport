/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for real art resolver (B-099, D-113).
 *
 * Synthetic fixtures only (no game data):
 *   - Name tables loaded from in-memory tilename.mes and facadename.mes
 *   - Primary key resolution (type 0 -> frame 0)
 *   - Missing primary -> alternate edge fallback chain
 *   - Missing alternate edge -> inverse pair fallback
 *   - Missing inverse pair -> base name fallback
 *   - Missing all -> non-zero error (-1)
 *   - Facade resolution (type 11 -> facade frame from word)
 *   - Missing facade art -> non-zero error (-1)
 *   - Non-tile kinds (objects, players) return non-zero (fallback swatch)
 *   - Heap allocation lifecycle (arc_tileres_new / arc_tileres_free)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/tileres.h"
#include "art/tileaid.h"
#include "fmt/fmt.h"
#include "map/mapsource.h"

static int fails = 0;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define MAX_MEM_FILES 32

typedef struct {
    char   path[128];
    char  *data;
    size_t size;
} mem_file;

typedef struct {
    mem_file files[MAX_MEM_FILES];
    size_t   count;
} mem_fs;

static int path_match(const char *a, const char *b)
{
    if (!a || !b) { return 0; }
    while (*a && *b) {
        char ca = *a;
        char cb = *b;
        if (ca == '/') { ca = '\\'; }
        if (cb == '/') { cb = '\\'; }
        if (ca >= 'A' && ca <= 'Z') { ca = (char)(ca + ('a' - 'A')); }
        if (cb >= 'A' && cb <= 'Z') { cb = (char)(cb + ('a' - 'A')); }
        if (ca != cb) { return 0; }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static int mem_read_cb(void *ctx, const char *path, void **data, size_t *size)
{
    mem_fs *fs = (mem_fs *)ctx;
    if (!fs || !path || !data || !size) { return -1; }
    for (size_t i = 0; i < fs->count; i++) {
        if (path_match(fs->files[i].path, path)) {
            size_t n = fs->files[i].size;
            void *buf = malloc(n ? n : 1);
            if (!buf) { return -1; }
            if (n) { memcpy(buf, fs->files[i].data, n); }
            *data = buf;
            *size = n;
            return 0;
        }
    }
    return -1;
}

static int mem_exists_cb(void *ctx, const char *path)
{
    mem_fs *fs = (mem_fs *)ctx;
    if (!fs || !path) { return 0; }
    for (size_t i = 0; i < fs->count; i++) {
        if (path_match(fs->files[i].path, path)) {
            return 1;
        }
    }
    return 0;
}

static void mem_fs_add(mem_fs *fs, const char *path, const void *data, size_t size)
{
    if (!fs || fs->count >= MAX_MEM_FILES) { return; }
    mem_file *f = &fs->files[fs->count++];
    strncpy(f->path, path, sizeof(f->path) - 1);
    f->path[sizeof(f->path) - 1] = '\0';
    f->size = size;
    f->data = malloc(size ? size : 1);
    if (size && data) {
        memcpy(f->data, data, size);
    }
}

static void mem_fs_clear(mem_fs *fs)
{
    if (!fs) { return; }
    for (size_t i = 0; i < fs->count; i++) {
        free(fs->files[i].data);
    }
    memset(fs, 0, sizeof *fs);
}

static arc_map_source make_source(mem_fs *fs)
{
    arc_map_source s;
    memset(&s, 0, sizeof s);
    s.ctx    = fs;
    s.read   = mem_read_cb;
    s.exists = mem_exists_cb;
    return s;
}

static const char s_tilename_mes[] =
    "{0}{drt0}\n"
    "{1}{grass}\n"
    "{2}{dirt}\n"
    "{100}{stone}\n"
    "{200}{rug}\n"
    "{300}{wood}\n";

static const char s_facadename_mes[] =
    "{10}{Rug}\n"
    "{83}{BlackRootInteriorFloor}\n"
    "{228}{Tulla Pad}\n";

static void test_init_and_tables(void)
{
    mem_fs fs;
    memset(&fs, 0, sizeof fs);
    mem_fs_add(&fs, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    mem_fs_add(&fs, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));

    arc_map_source src = make_source(&fs);
    arc_tileres tr;
    EXPECT(arc_tileres_init(&tr, src) == 0);
    EXPECT(tr.tile_table_loaded == 1);
    EXPECT(tr.facade_table_loaded == 1);

    arc_tileres_destroy(&tr);
    mem_fs_clear(&fs);

    /* Missing tilename.mes must return non-zero */
    mem_fs fs_no_tile;
    memset(&fs_no_tile, 0, sizeof fs_no_tile);
    mem_fs_add(&fs_no_tile, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));
    arc_map_source src_no_tile = make_source(&fs_no_tile);
    EXPECT(arc_tileres_init(&tr, src_no_tile) != 0);
    mem_fs_clear(&fs_no_tile);

    /* Missing facadename.mes must return non-zero */
    mem_fs fs_no_fac;
    memset(&fs_no_fac, 0, sizeof fs_no_fac);
    mem_fs_add(&fs_no_fac, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    arc_map_source src_no_fac = make_source(&fs_no_fac);
    EXPECT(arc_tileres_init(&tr, src_no_fac) != 0);
    mem_fs_clear(&fs_no_fac);
}

static void test_primary_key_hit(void)
{
    mem_fs fs;
    memset(&fs, 0, sizeof fs);
    mem_fs_add(&fs, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    mem_fs_add(&fs, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));
    /* Primary key for solid drt0 base tile: raw_edge=0, raw_frame=0 */
    mem_fs_add(&fs, "art\\tile\\drt0bse0a.art", "dummy", 5);

    arc_map_source src = make_source(&fs);
    arc_tileres tr;
    EXPECT(arc_tileres_init(&tr, src) == 0);

    arc_tile_aid aid;
    memset(&aid, 0, sizeof aid);
    aid.tile_type  = 1;
    aid.flippable1 = 1;
    aid.flippable2 = 1;
    aid.num1       = 0;
    aid.num2       = 0;
    aid.raw_edge   = 0;
    aid.raw_frame  = 0;

    uint32_t raw = 0;
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_OK);

    char path[ARC_SCENE_PATH_MAX];
    uint32_t frame = 999;
    int rc = arc_tileres_resolve_art(&tr, ARC_SCENE_ART_TILE, raw, path, sizeof path, &frame, NULL);
    EXPECT(rc == 0);
    EXPECT(strcmp(path, "art\\tile\\drt0bse0a.art") == 0);
    EXPECT(frame == 0);

    arc_tileres_destroy(&tr);
    mem_fs_clear(&fs);
}

static void test_alternate_edge_fallback(void)
{
    mem_fs fs;
    memset(&fs, 0, sizeof fs);
    mem_fs_add(&fs, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    mem_fs_add(&fs, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));

    arc_map_source src = make_source(&fs);
    arc_tileres tr;
    EXPECT(arc_tileres_init(&tr, src) == 0);

    /* Mirrored transition between grass (order 1) and dirt (order 2), edge 3, mirrored 1 */
    arc_tile_aid aid;
    memset(&aid, 0, sizeof aid);
    aid.tile_type  = 1;
    aid.flippable1 = 1;
    aid.flippable2 = 1;
    aid.num1       = 1;
    aid.num2       = 2;
    aid.raw_edge   = 3;
    aid.raw_frame  = 0;
    aid.mirrored   = 1;

    uint32_t raw = 0;
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_OK);

    char primary_key[ARC_SCENE_PATH_MAX];
    EXPECT(arc_tile_aid_build_key(&aid, arc_tile_table_lookup, &tr.tile_table,
                                  primary_key, sizeof primary_key) == ARC_FMT_OK);

    char alt_key[ARC_SCENE_PATH_MAX];
    EXPECT(arc_tile_aid_build_fallback_key(&aid, arc_tile_table_lookup, &tr.tile_table,
                                           ARC_TILE_FALLBACK_ALTERNATE_EDGE,
                                           alt_key, sizeof alt_key) == ARC_FMT_OK);
    EXPECT(strcmp(primary_key, alt_key) != 0);

    /* Do NOT add primary_key; add ONLY alt_key */
    mem_fs_add(&fs, alt_key, "alt", 3);

    char path[ARC_SCENE_PATH_MAX];
    uint32_t frame = 999;
    int rc = arc_tileres_resolve_art(&tr, ARC_SCENE_ART_TILE, raw, path, sizeof path, &frame, NULL);
    EXPECT(rc == 0);
    EXPECT(strcmp(path, alt_key) == 0);
    EXPECT(frame == 0);

    arc_tileres_destroy(&tr);
    mem_fs_clear(&fs);
}

static void test_inverse_pair_and_base_fallback(void)
{
    mem_fs fs;
    memset(&fs, 0, sizeof fs);
    mem_fs_add(&fs, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    mem_fs_add(&fs, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));

    arc_map_source src = make_source(&fs);
    arc_tileres tr;
    EXPECT(arc_tileres_init(&tr, src) == 0);

    arc_tile_aid aid;
    memset(&aid, 0, sizeof aid);
    aid.tile_type  = 1;
    aid.flippable1 = 1;
    aid.flippable2 = 1;
    aid.num1       = 1;
    aid.num2       = 2;
    aid.raw_edge   = 1;
    aid.raw_frame  = 0;
    aid.mirrored   = 0;

    uint32_t raw = 0;
    EXPECT(arc_tile_aid_encode(&aid, &raw) == ARC_FMT_OK);

    char inv_key[ARC_SCENE_PATH_MAX];
    EXPECT(arc_tile_aid_build_fallback_key(&aid, arc_tile_table_lookup, &tr.tile_table,
                                           ARC_TILE_FALLBACK_INVERSE_PAIR,
                                           inv_key, sizeof inv_key) == ARC_FMT_OK);

    /* Case A: inverse pair present, primary absent */
    mem_fs_add(&fs, inv_key, "inv", 3);

    char path[ARC_SCENE_PATH_MAX];
    uint32_t frame = 999;
    int rc = arc_tileres_resolve_art(&tr, ARC_SCENE_ART_TILE, raw, path, sizeof path, &frame, NULL);
    EXPECT(rc == 0);
    EXPECT(strcmp(path, inv_key) == 0);
    EXPECT(frame == 0);

    /* Case B: inverse pair removed, base name 1 added */
    mem_fs_clear(&fs);
    mem_fs_add(&fs, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    mem_fs_add(&fs, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));
    char base_key[ARC_SCENE_PATH_MAX];
    EXPECT(arc_tile_aid_build_fallback_key(&aid, arc_tile_table_lookup, &tr.tile_table,
                                           ARC_TILE_FALLBACK_BASE_NAME1,
                                           base_key, sizeof base_key) == ARC_FMT_OK);
    mem_fs_add(&fs, base_key, "base1", 5);

    frame = 999;
    rc = arc_tileres_resolve_art(&tr, ARC_SCENE_ART_TILE, raw, path, sizeof path, &frame, NULL);
    EXPECT(rc == 0);
    EXPECT(strcmp(path, base_key) == 0);
    EXPECT(frame == 0);

    /* Case C: all missing */
    mem_fs_clear(&fs);
    mem_fs_add(&fs, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    mem_fs_add(&fs, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));

    frame = 999;
    rc = arc_tileres_resolve_art(&tr, ARC_SCENE_ART_TILE, raw, path, sizeof path, &frame, NULL);
    EXPECT(rc != 0);

    arc_tileres_destroy(&tr);
    mem_fs_clear(&fs);
}

static void test_facade_resolution(void)
{
    mem_fs fs;
    memset(&fs, 0, sizeof fs);
    mem_fs_add(&fs, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    mem_fs_add(&fs, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));
    mem_fs_add(&fs, "art\\facade\\BlackRootInteriorFloor.art", "facade", 6);

    arc_map_source src = make_source(&fs);
    arc_tileres tr;
    EXPECT(arc_tileres_init(&tr, src) == 0);

    /* Facade ArtID: number 83, frame 42, type 11 */
    arc_facade_aid aid;
    memset(&aid, 0, sizeof aid);
    aid.art_type      = ARC_AID_TYPE_FACADE;
    aid.facade_number = 83;
    aid.frame         = 42;

    uint32_t raw = 0;
    EXPECT(arc_facade_aid_encode(&aid, &raw) == ARC_FMT_OK);

    char path[ARC_SCENE_PATH_MAX];
    uint32_t frame = 0;
    int rc = arc_tileres_resolve_art(&tr, ARC_SCENE_ART_TILE, raw, path, sizeof path, &frame, NULL);
    EXPECT(rc == 0);
    EXPECT(strcmp(path, "art\\facade\\BlackRootInteriorFloor.art") == 0);
    EXPECT(frame == 42);

    /* Hide the art file while keeping the facade name registered. */
    fs.count--;
    frame = UINT32_MAX;
    rc = arc_tileres_resolve_art(&tr, ARC_SCENE_ART_TILE, raw, path, sizeof path, &frame, NULL);
    EXPECT(rc == -1);
    EXPECT(frame == UINT32_MAX);
    fs.count++;

    arc_tileres_destroy(&tr);
    rc = arc_tileres_resolve_art(&tr, ARC_SCENE_ART_TILE, raw, path, sizeof path, &frame, NULL);
    EXPECT(rc == -1);
    mem_fs_clear(&fs);
}

static void test_non_tile_kinds_and_lifecycle(void)
{
    mem_fs fs;
    memset(&fs, 0, sizeof fs);
    mem_fs_add(&fs, "art\\tile\\tilename.mes", s_tilename_mes, strlen(s_tilename_mes));
    mem_fs_add(&fs, "art\\facade\\facadename.mes", s_facadename_mes, strlen(s_facadename_mes));

    arc_map_source src = make_source(&fs);
    arc_tileres *tr = arc_tileres_new(src);
    EXPECT(tr != NULL);

    char path[ARC_SCENE_PATH_MAX];
    uint32_t frame = 0;

    /* Objects and players return non-zero (unmapped -> fallback swatch) */
    EXPECT(arc_tileres_resolve_art(tr, ARC_SCENE_ART_OBJECT, 100, path, sizeof path, &frame, NULL) != 0);
    EXPECT(arc_tileres_resolve_art(tr, ARC_SCENE_ART_PLAYER, 1, path, sizeof path, &frame, NULL) != 0);

    /* Bad args */
    EXPECT(arc_tileres_resolve_art(NULL, ARC_SCENE_ART_TILE, 0, path, sizeof path, &frame, NULL) != 0);
    EXPECT(arc_tileres_resolve_art(tr, ARC_SCENE_ART_TILE, 0, NULL, 0, &frame, NULL) != 0);

    arc_tileres_free(tr);
    mem_fs_clear(&fs);
}

int main(void)
{
    test_init_and_tables();
    test_primary_key_hit();
    test_alternate_edge_fallback();
    test_inverse_pair_and_base_fallback();
    test_facade_resolution();
    test_non_tile_kinds_and_lifecycle();

    if (fails) {
        printf("test_tileres: %d FAILED\n", fails);
        return 1;
    }
    printf("test_tileres: OK\n");
    return 0;
}
