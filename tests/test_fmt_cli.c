/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arcport-fmt CLI regression (B-054 validator): synthetic ART files placed as
 * data/ loose files in a temp install dir; the tool must FAIL (nonzero) on
 * trailing bytes and on frames it cannot validate, and pass a clean file.
 * All bytes are invented; no game data (CLAUDE.md / LEGAL §3).
 * Usage: test_fmt_cli <path-to-arcport-fmt> <scratch-dir> */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "fmt/art.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bzeros(buf *x, size_t n) { while (n--) { uint8_t z = 0; bput(x, &z, 1); } }

/* Static, 1 palette, 8 stored directions (B-067/SA-02 §2.4), one w x h frame per
 * direction, each with a data_size-byte blob of index 1. */
static buf make_art(uint32_t w, uint32_t h, uint32_t data_size, size_t trailing)
{
    buf x = {0};
    bu32(&x, ARC_ART_FLAG_STATIC); bu32(&x, 8); bu32(&x, 8);
    bu32(&x, 1); bu32(&x, 0); bu32(&x, 0); bu32(&x, 0);   /* paletteId */
    bu32(&x, 0); bu32(&x, 1);                             /* actionFrame, frameCount */
    bzeros(&x, 32);
    for (int d = 0; d < 8; d++) { bu32(&x, data_size); } /* 8 populated directions */
    bzeros(&x, 32);
    uint8_t e1[4] = { 0xFF, 0, 0, 0xFF };
    bzeros(&x, 4); bput(&x, e1, 4); bzeros(&x, 1024 - 8);   /* palette block */
    for (int d = 0; d < 8; d++) {                          /* 8 frame headers first */
        bu32(&x, w); bu32(&x, h); bu32(&x, data_size); bzeros(&x, 16);
    }
    for (int d = 0; d < 8; d++) {                          /* then 8 blobs */
        for (uint32_t i = 0; i < data_size; i++) { uint8_t one = 1; bput(&x, &one, 1); }
    }
    bzeros(&x, trailing);
    return x;
}

static buf make_bik(size_t trailing)
{
    buf x = {0};
    bput(&x, "BIKi", 4);
    bu32(&x, 56u);           /* file_size_minus_8 = 64 - 8 */
    bu32(&x, 1u);            /* frame_count */
    bu32(&x, 12u);           /* max_frame_size */
    bu32(&x, 1u);            /* internal_frames */
    bu32(&x, 64u);           /* width */
    bu32(&x, 48u);           /* height */
    bu32(&x, 24u);           /* fps_num */
    bu32(&x, 1u);            /* fps_den */
    bu32(&x, 0u);            /* video_flags */
    bu32(&x, 0u);            /* audio_track_count */
    bu32(&x, 52u | 1u);      /* frame 0 offset (keyframe) */
    bu32(&x, 64u);           /* frame 1 end offset */
    bput(&x, "ARCB", 4);
    bu32(&x, 0xFF203040u);
    bu32(&x, 0xFFE0C080u);
    bzeros(&x, trailing);
    return x;
}

static int run_tool_kind(const char *tool, const char *kind, const char *dir,
                         const char *subdir, const char *name, buf data)
{
    char path[1024], cmd[3072];
    snprintf(path, sizeof path, "%s/data/%s/%s", dir, subdir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); fails++; return -1; }
    fwrite(data.b, 1, data.n, f);
    fclose(f);
    free(data.b);
    snprintf(cmd, sizeof cmd, "\"%s\" info %s \"%s\" %s/%s > /dev/null 2>&1",
             tool, kind, dir, subdir, name);
    return system(cmd);
}

static int run_tool(const char *tool, const char *dir, const char *name, buf art)
{
    return run_tool_kind(tool, "art", dir, "art", name, art);
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: test_fmt_cli <arcport-fmt> <scratch>\n"); return 2; }
    const char *tool = argv[1], *dir = argv[2];
    char p[1024];
    mkdir(dir, 0755);
    snprintf(p, sizeof p, "%s/data", dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/data/art", dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/data/movies", dir); mkdir(p, 0755);

    EXPECT(run_tool(tool, dir, "ok.art", make_art(2, 2, 4, 0)) == 0);
    EXPECT(run_tool(tool, dir, "trail.art", make_art(2, 2, 4, 3)) != 0);      /* byte accounting */
    EXPECT(run_tool(tool, dir, "zeropx.art", make_art(0, 2, 4, 0)) != 0);     /* blob, no pixels */
    EXPECT(run_tool(tool, dir, "huge.art", make_art(65536, 2048, 4, 0)) != 0);/* >64 MiB: unchecked */
    EXPECT(run_tool(tool, dir, "empty.art", make_art(0, 0, 0, 0)) == 0);      /* 0x0, no blob: fine */

    EXPECT(run_tool_kind(tool, "bik", dir, "movies", "ok.bik", make_bik(0)) == 0);
    EXPECT(run_tool_kind(tool, "bik", dir, "movies", "trail.bik", make_bik(4)) != 0);

    if (fails) { printf("test_fmt_cli: %d FAILED\n", fails); return 1; }
    printf("test_fmt_cli: OK\n");
    return 0;
}
