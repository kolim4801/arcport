/* SPDX-License-Identifier: GPL-3.0-or-later */
/* End-to-end map-loader test over the VFS-backed source (B-064). Lays a
 * SYNTHETIC loose install (modules/Arcanum/maps/testmap/...) with invented
 * bytes — no game data (CLAUDE.md / LEGAL §3) — opens it through arc_vfs, and
 * drives the loader through arc_map_source_vfs. Proves the VFS bridge + lazy
 * per-sector decode + the walkable mask on a real overlay.
 *
 * argv[1] = a scratch directory to build the install under (CMake supplies one). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "fmt/fmt.h"
#include "fmt/mapkey.h"
#include "fmt/sec.h"
#include "map/maploader.h"
#include "map/mapsource_vfs.h"
#include "vfs/vfs.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu64(buf *x, uint64_t v) { for (int i = 0; i < 8; i++) { uint8_t c = (uint8_t)(v >> (8 * i)); bput(x, &c, 1); } }
static void bzeros(buf *x, size_t n) { while (n--) { uint8_t z = 0; bput(x, &z, 1); } }

static buf make_sec(uint32_t tileword, unsigned bx, unsigned by)
{
    buf x = {0};
    bu32(&x, 0);
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) { bu32(&x, tileword); }
    bu32(&x, 0);
    for (unsigned i = 0; i < 256; i++) { bu32(&x, 0xABCD0000u + i); }
    bi32(&x, ARC_SEC_VER_FULL);
    bi32(&x, 0);
    bzeros(&x, ARC_SEC_SECTORSCRIPT_SIZE);
    bzeros(&x, ARC_SEC_0003_SIZE);
    uint8_t mask[ARC_SEC_BLOCKMASK_BYTES] = {0};
    unsigned idx = by * 64u + bx;
    mask[idx >> 3] |= (uint8_t)(1u << (idx & 7));
    bput(&x, mask, sizeof mask);
    bi32(&x, 0);
    return x;
}
static buf make_prp(uint64_t lx, uint64_t ly)
{
    buf x = {0};
    bu32(&x, 0); bu32(&x, 0); bu64(&x, lx); bu64(&x, ly);
    return x;
}

static void write_file(const char *path, const buf *b)
{
    FILE *f = fopen(path, "wb");
    EXPECT(f != NULL);
    if (f) { EXPECT(fwrite(b->b, 1, b->n, f) == b->n); fclose(f); }
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s <scratch_dir>\n", argv[0]); return 2; }
    const char *root = argv[1];
    char d[1024], p[1200];

    /* Build <root>/modules/Arcanum/maps/testmap/ (loose VFS layer 5). */
    mkdir(root, 0777);
    snprintf(d, sizeof d, "%s/modules", root);                mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum", root);        mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps", root);   mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps/testmap", root); mkdir(d, 0777);

    buf prp = make_prp(128, 128);
    snprintf(p, sizeof p, "%s/map.prp", d); write_file(p, &prp); free(prp.b);

    /* Two sectors; sector (0,0) blocks tile (5,3). */
    for (uint32_t sy = 0; sy < 2; sy++) {
        for (uint32_t sx = 0; sx < 2; sx++) {
            buf s = make_sec(0x2A, 5, 3);
            unsigned long long key = (unsigned long long)arc_sector_key(sx, sy);
            snprintf(p, sizeof p, "%s/%llu.sec", d, key);
            write_file(p, &s);
            free(s.b);
        }
    }

    snprintf(d, sizeof d, "%s/modules/Arcanum/proto", root); mkdir(d, 0777);
    buf empty = {0};
    snprintf(p, sizeof p, "%s/000042 - z.pro", d); write_file(p, &empty);
    snprintf(p, sizeof p, "%s/000042 - a.pro", d); write_file(p, &empty);

    char err[256] = {0};
    arc_vfs *v = arc_vfs_open(root, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { printf("vfs open failed: %s\n", err); return 1; }

    arc_map_source ms = arc_map_source_vfs(v);
    EXPECT(ms.read != NULL);
    char resolved[128];
    EXPECT(ms.resolve(ms.ctx, "proto\\000042 - *.pro", resolved, sizeof resolved) == 0);
    EXPECT(strcmp(resolved, "proto\\000042 - a.pro") == 0);
    EXPECT(ms.resolve(ms.ctx, "proto\\000043 - *.pro", resolved, sizeof resolved) != 0);
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(m != NULL);

    uint64_t map_gen = arc_map_loader_map_generation(m);
    EXPECT(arc_map_loader_open(m, "maps\\testmap") == ARC_FMT_OK);
    EXPECT(arc_map_loader_map_generation(m) == map_gen + 1u);
    map_gen = arc_map_loader_map_generation(m);
    EXPECT(arc_map_loader_width(m) == 128 && arc_map_loader_height(m) == 128);

    /* Lazy: one sector in view => one decode. */
    EXPECT(arc_map_loader_view(m, 0, 0, 64, 64) == 1);
    EXPECT(arc_map_loader_decode_count(m) == 1);
    EXPECT(arc_map_tile(m, 5, 3) == 0x2A);
    EXPECT(arc_map_blocked(m, 5, 3) == 1);
    EXPECT(arc_map_walkable(m, 6, 3) == 1);

    /* Widen: the second row/col of sectors decodes now (lazily). */
    EXPECT(arc_map_loader_view(m, 0, 0, 128, 128) == 4);
    EXPECT(arc_map_loader_decode_count(m) == 4);
    EXPECT(arc_map_loader_map_generation(m) == map_gen);

    uint64_t slot_gen = 0;
    EXPECT(arc_map_loader_sector_sec_gen(m, 1, 0, &slot_gen) != NULL);
    EXPECT(slot_gen != 0);

    uint64_t live_gen = arc_map_loader_generation(m);
    EXPECT(arc_map_loader_view_hysteresis(m, 0, 0, 64, 64, 64) == 4);
    EXPECT(arc_map_loader_resident_sectors(m) == 4);
    EXPECT(arc_map_loader_generation(m) == live_gen);
    EXPECT(arc_map_loader_map_generation(m) == map_gen);
    uint64_t kept_gen = 0;
    EXPECT(arc_map_loader_sector_sec_gen(m, 1, 0, &kept_gen) != NULL);
    EXPECT(kept_gen == slot_gen);

    EXPECT(arc_map_loader_transition(m, "maps\\testmap") == ARC_FMT_OK);
    EXPECT(arc_map_loader_map_generation(m) == map_gen + 1u);
    map_gen = arc_map_loader_map_generation(m);
    live_gen = arc_map_loader_generation(m);
    EXPECT(arc_map_loader_resident_sectors(m) == 0);

    EXPECT(arc_map_loader_warm_sector(m, 1, 0) == 1);
    uint64_t warmed_decodes = arc_map_loader_decode_count(m);
    EXPECT(arc_map_loader_warm_sector(m, 1, 0) == 0);
    EXPECT(arc_map_loader_generation(m) == live_gen);
    EXPECT(arc_map_loader_resident_sectors(m) == 0);

    uint64_t new_slot_gen = slot_gen;
    EXPECT(arc_map_loader_sector_sec_gen(m, 1, 0, &new_slot_gen) == NULL);
    EXPECT(new_slot_gen == 0);
    EXPECT(arc_map_loader_view(m, 64, 0, 64, 64) == 1);
    EXPECT(arc_map_loader_decode_count(m) == warmed_decodes);
    EXPECT(arc_map_loader_map_generation(m) == map_gen);
    EXPECT(arc_map_loader_sector_sec_gen(m, 1, 0, &new_slot_gen) != NULL);
    EXPECT(new_slot_gen != 0 && new_slot_gen != slot_gen);

    arc_map_loader_free(m);
    arc_map_source_vfs_free(&ms);
    arc_vfs_close(v);

    if (fails) { printf("maploader_vfs: %d FAIL\n", fails); return 1; }
    printf("maploader_vfs: OK\n");
    return 0;
}
