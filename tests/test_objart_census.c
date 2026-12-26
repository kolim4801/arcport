/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Acceptance tests for arcport-fmt census objart (B-100, D-115).
 *
 * Synthetic fixtures only (LEGAL §3 clean-room compliant):
 *   - Builds a synthetic install with:
 *     * art/scenery/scenery.mes with synthetic entries
 *     * art/scenery/synth_scenery.art (valid static ART)
 *     * 1 map (m1) with 1 sector containing:
 *       1) Scenery object (valid AID, table match, file exists, parse ok)
 *       2) Scenery object (unmapped AID in mes -> key_missing)
 *       3) Item object (table missing)
 *       4) Scenery object skipped by OFF flag (0x02)
 *       5) Scenery object skipped by DESTROYED flag (0x01)
 *       6) Scenery object skipped by DONT_DRAW flag (0x100)
 *       7) Scenery object skipped by INVISIBLE flag (0x200)
 *   - Invokes arcport-fmt census objart <scratch_dir>
 *   - Verifies exact aggregate counts on stdout:
 *     total_objects, skipped_by_flags, per-nibble counts, distinct_keys, missing_keys
 *   - Verifies error paths (missing directory exits nonzero)
 *
 * Usage: test_objart_census <path-to-arcport-fmt> <scratch-dir>
 */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "art/objaid.h"
#include "fmt/art.h"
#include "fmt/fmt.h"
#include "fmt/sec.h"
#include "map/objfield.h"

static int fails = 0;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;

static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = (uint8_t *)realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bi16(buf *x, int16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)((uint16_t)v >> 8)); }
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

static void put_instance(buf *x, uint32_t type, uint32_t aid, uint32_t flags)
{
    bu32(x, 0x00000077);                                                /* version */
    bu8(x, 1); bu8(x, 0); bzeros(x, 6); bi32(x, 100); bzeros(x, 12);   /* protoId A */
    bu8(x, 2); bu8(x, 0); bzeros(x, 6); bi32(x, 0); bzeros(x, 12);     /* objectId GUID */
    bu32(x, type);                                                      /* objectType */
    bi16(x, 1);                                                         /* propCollectionItems */

    /* Bitmap: bit 0 (CurrentAid), bit 1 (Location), and bit 18 (ObjectFlags) */
    unsigned blen = (type >= 5 && type <= 14) ? 16 : 12;
    bu8(x, 0x03); /* bit 0 (CurrentAid) and bit 1 (Location) set */
    bu8(x, 0x00);
    bu8(x, 0x04); /* bit 18 set (bit 2 of byte 2) */
    bzeros(x, blen - 3);

    /* Properties in bit order:
     * bit 0: u32 aid
     * bit 1: i64 location (1-byte presence flag, then tileX in low 32, tileY in high 32)
     * bit 18: u32 flags */
    bu32(x, aid);
    bu8(x, 1);
    bu32(x, 10); bu32(x, 10); /* location tile (10, 10) */
    bu32(x, flags);
}

static void put_instance_no_loc(buf *x, uint32_t type, uint32_t aid, uint32_t flags)
{
    bu32(x, 0x00000077);
    bu8(x, 1); bu8(x, 0); bzeros(x, 6); bi32(x, 100); bzeros(x, 12);
    bu8(x, 2); bu8(x, 0); bzeros(x, 6); bi32(x, 0); bzeros(x, 12);
    bu32(x, type);
    bi16(x, 1);

    unsigned blen = (type >= 5 && type <= 14) ? 16 : 12;
    bu8(x, 0x01); /* bit 0 only (Location absent) */
    bu8(x, 0x00);
    bu8(x, 0x04);
    bzeros(x, blen - 3);

    bu32(x, aid);
    bu32(x, flags);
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

static int run_tool(const char *tool, const char *arg1, const char *arg2, const char *arg3,
                    char *out_buf, size_t out_cap)
{
    int pipefd[2];
    if (pipe(pipefd) != 0) { return -1; }

    pid_t pid = fork();
    if (pid < 0) { return -1; }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        execl(tool, tool, arg1, arg2, arg3, (char *)NULL);
        _exit(127);
    }

    close(pipefd[1]);
    size_t total = 0;
    while (total + 1 < out_cap) {
        ssize_t n = read(pipefd[0], out_buf + total, out_cap - 1 - total);
        if (n <= 0) { break; }
        total += (size_t)n;
    }
    out_buf[total] = '\0';
    close(pipefd[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status)) { return WEXITSTATUS(status); }
    return -1;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: test_objart_census <tool_path> <scratch_dir>\n");
        return 1;
    }
    const char *tool = argv[1];
    const char *root = argv[2];

    char p[2048];
    mkdir(root, 0777);
    snprintf(p, sizeof p, "%s/modules", root);                mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum", root);        mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps", root);   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1", root); mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data", root);                   mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art", root);              mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/art/scenery", root);      mkdir(p, 0777);

    /* 1. Scenery message table */
    const char *scenery_mes = "{100}{art\\scenery\\synth_scenery.art}\n";
    snprintf(p, sizeof p, "%s/data/art/scenery/scenery.mes", root);
    write_file(p, scenery_mes, strlen(scenery_mes));

    /* 2. Scenery ART file */
    buf art = make_valid_art(16, 16, 16);
    snprintf(p, sizeof p, "%s/data/art/scenery/synth_scenery.art", root);
    write_file(p, art.b, art.n);
    free(art.b);

    /* 3. map.prp */
    uint8_t prp[32];
    memset(prp, 0, sizeof prp);
    prp[0] = 0; /* baseTerrain */
    /* limitX = 64, limitY = 64 (1 sector) */
    prp[8] = 64; prp[16] = 64;
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1/map.prp", root);
    write_file(p, prp, sizeof prp);

    /* 4. 0.sec with 10 objects */
    buf sec = {0};
    bu32(&sec, 0); /* 0 lights */
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) { bu32(&sec, 1); } /* ground tiles */
    bu32(&sec, 1); /* no roofs */
    bi32(&sec, ARC_SEC_VER_NO_INFO);

    /* Object 1: Scenery 100 with rotation (2 << 11), active -> key_ok, file_exists, parse_ok, static_rotation_collapsed */
    put_instance(&sec, ARC_OBJ_TYPE_SCENERY, (4u << 28) | (100u << 19) | (2u << 11), 0);

    /* Object 2: Scenery 400, active -> key_missing */
    put_instance(&sec, ARC_OBJ_TYPE_SCENERY, (4u << 28) | (400u << 19), 0);

    /* Object 3: Item 50, active -> table_missing */
    put_instance(&sec, ARC_OBJ_TYPE_GENERIC, (6u << 28) | (50u << 17), 0);

    /* Object 4: Scenery 100, OFF (0x2) -> skipped_by_flags */
    put_instance(&sec, ARC_OBJ_TYPE_SCENERY, (4u << 28) | (100u << 19) | (2u << 11), ARC_OBJ_FLAG_OFF);

    /* Object 5: Scenery 100, DESTROYED (0x1) -> skipped_by_flags */
    put_instance(&sec, ARC_OBJ_TYPE_SCENERY, (4u << 28) | (100u << 19) | (2u << 11), ARC_OBJ_FLAG_DESTROYED);

    /* Object 6: Scenery 100, DONT_DRAW (0x100) -> skipped_by_flags */
    put_instance(&sec, ARC_OBJ_TYPE_SCENERY, (4u << 28) | (100u << 19) | (2u << 11), ARC_OBJ_FLAG_DONT_DRAW);

    /* Object 7: Scenery 100, INVISIBLE (0x200) -> skipped_by_flags */
    put_instance(&sec, ARC_OBJ_TYPE_SCENERY, (4u << 28) | (100u << 19) | (2u << 11), ARC_OBJ_FLAG_INVISIBLE);

    /* Object 8: Scenery with aid == 0 -> skipped_null_aid */
    put_instance(&sec, ARC_OBJ_TYPE_SCENERY, 0u, 0);

    /* Object 9: Scenery without location -> skipped_no_location */
    put_instance_no_loc(&sec, ARC_OBJ_TYPE_SCENERY, (4u << 28) | (100u << 19), 0);

    /* Object 10: Unknown art type nibble 15 -> invalid_art_type */
    put_instance(&sec, ARC_OBJ_TYPE_SCENERY, (15u << 28) | 1u, 0);

    bi32(&sec, 10); /* declared object count */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/m1/0.sec", root);
    write_file(p, sec.b, sec.n);
    free(sec.b);

    /* Run census objart */
    char out[8192];
    int rc = run_tool(tool, "census", "objart", root, out, sizeof out);
    EXPECT(rc == 0);

    /* Verify aggregate output contains expected strings */
    EXPECT(strstr(out, "census objart: total_objects=10 drawn_objects=4 skipped_total=6") != NULL);
    EXPECT(strstr(out, "destroyed=1 off=1 dont_draw=1 invisible=1 inventory=0") != NULL);
    EXPECT(strstr(out, "census objart: skipped_objects skipped_null_aid=1 skipped_no_location=1 field_errors=0") != NULL);
    EXPECT(strstr(out, "census objart: invalid_art_type=1") != NULL);

    /* Scenery nibble 4 */
    EXPECT(strstr(out, "nibble 4: count=6 key_ok=5 key_missing=1 table_missing=0 file_exists=5 parse_ok=5 frame_oob=0 rotation_oob=0 static_rotation_collapsed=5 invalid_art_type=0") != NULL);

    /* Item nibble 6 */
    EXPECT(strstr(out, "nibble 6: count=1 key_ok=0 key_missing=1 table_missing=1") != NULL);

    /* Nibble 15 */
    EXPECT(strstr(out, "nibble 15: count=1 key_ok=0 key_missing=0 table_missing=0 file_exists=0 parse_ok=0 frame_oob=0 rotation_oob=0 static_rotation_collapsed=0 invalid_art_type=1") != NULL);

    /* Distinct keys */
    EXPECT(strstr(out, "distinct_keys total=1 missing=0") != NULL);
    EXPECT(strstr(out, "census objart: static_lenient total=0") != NULL);
    EXPECT(strstr(out, "census objart: parse_failures distinct_parse_fail_files=0") != NULL);

    /* Error test: missing directory */
    rc = run_tool(tool, "census", "objart", "/nonexistent_dir_b100", out, sizeof out);
    EXPECT(rc != 0);

    if (fails == 0) {
        printf("test_objart_census: all tests passed\n");
        return 0;
    } else {
        printf("test_objart_census: %d failures\n", fails);
        return 1;
    }
}
