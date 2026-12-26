/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Invented loose-layer install only; never uses the user's game assets. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "synthetic_install.h"
static int failures;
#define EXPECT(x)                                                                                  \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)
static void wr32(uint8_t *b, uint32_t x) {
    for (unsigned i = 0; i < 4; i++)
        b[i] = (uint8_t)(x >> (8 * i));
}
static void writefile(const char *root, const char *name, const void *b, size_t n) {
    char p[2048];
    snprintf(p, sizeof p, "%s/%s", root, name);
    FILE *f = fopen(p, "wb");
    if (!f)
        exit(2);
    EXPECT(fwrite(b, 1, n, f) == n);
    fclose(f);
}
static void md(const char *root, const char *name) {
    char p[2048];
    snprintf(p, sizeof p, "%s/%s", root, name);
    mkdir(p, 0755);
}
/* Build an 8-direction Static ART into b (pre-zeroed, >= 1460 B). Every one of
 * the 8 stored directions carries one frame of w*h with `ds` pixel bytes copied
 * from blob[ds] (B-067/D-057: Static stores 8 directions, not 1). b+0x08 is the
 * informational rotationCount field; b+0x24 is paletteData1 slot0. One all-zero
 * palette block when pal != 0. Returns the total file length. */
static size_t build_art(uint8_t *b, uint32_t rotcount_field, uint32_t paldata1_0, int pal,
                        uint32_t w, uint32_t h, uint32_t ds, const uint8_t *blob) {
    wr32(b + 0, 1);              /* flags: Static */
    wr32(b + 4, 8);              /* frameRate */
    wr32(b + 8, rotcount_field); /* informational rotationCount field */
    wr32(b + 12, pal ? 1 : 0);   /* palette_id[0] */
    wr32(b + 32, 1);             /* frameCount (per direction) */
    wr32(b + 36, paldata1_0);    /* paletteData1 slot0 (secret-value probe) */
    for (unsigned d = 0; d < 8; d++)
        wr32(b + 68 + 4 * d, ds); /* per-direction dataSize totals */
    size_t off = 132;
    if (pal)
        off += 1024; /* one all-zero palette block */
    for (unsigned d = 0; d < 8; d++) {
        wr32(b + off, w);
        wr32(b + off + 4, h);
        wr32(b + off + 8, ds);
        off += 28;
    }
    for (unsigned d = 0; d < 8; d++) {
        memcpy(b + off, blob, ds);
        off += ds;
    }
    return off;
}
static char output[100000];
static int run(const char *tool, const char *root, const char *kind, const char *flag) {
    char cmd[4096], p[2048];
    snprintf(p, sizeof p, "%s/out.txt", root);
    snprintf(cmd, sizeof cmd, "\"%s\" census %s \"%s\" %s > \"%s\"", tool, kind, root, flag, p);
    int rc = system(cmd);
    FILE *f = fopen(p, "rb");
    if (!f)
        exit(2);
    size_t n = fread(output, 1, sizeof output - 1, f);
    output[n] = 0;
    fclose(f);
    return rc;
}
static void has(const char *s) {
    if (!strstr(output, s)) {
        fprintf(stderr, "missing: %s\n", s);
        failures++;
    }
}
int main(int argc, char **argv) {
    if (argc != 3)
        return 2;
    const char *tool = argv[1], *root = argv[2];
    mkdir(root, 0755);
    md(root, "data");
    md(root, "modules");
    md(root, "modules/Arcanum");
    md(root, "data/proto");
    md(root, "modules/Arcanum/proto");
    char stale[2048];
    snprintf(stale, sizeof stale, "%s/data/large.mes", root);
    remove(stale);
    for (unsigned i = 0; i < 25; i++) {
        snprintf(stale, sizeof stale, "%s/data/fail%02u.art", root, i);
        remove(stale);
    }
    /* 8-direction Static ART fixtures (B-067/D-057): 132-B header + 1024-B
     * palette + 8*28-B frame headers + 8*ds-B blobs. rotationCount field and
     * paletteData1 slot0 vary to exercise those histograms. */
    uint8_t art[1500] = {0};
    const uint8_t raw4[4] = {1, 1, 1, 1};     /* 2x2 raw: dataSize == w*h */
    const uint8_t rle2[2] = {0x04, 0x00};     /* run of 4 -> 4 px: dataSize < w*h */
    const uint8_t over5[5] = {1, 2, 3, 4, 5}; /* dataSize > w*h: oversized */
    size_t artn = build_art(art, 8, 0, 1, 2, 2, 4, raw4); /* good: 8 raw frames */
    writefile(root, "data/good.art", art, artn);
    writefile(root, "data/trailing.art", art, artn + 1); /* one trailing byte */
    memset(art, 0, sizeof art);
    build_art(art, 7, 1234567, 1, 2, 2, 2, rle2);
    writefile(root, "data/rle.art", art, 132 + 1024 + 8 * 28 + 8 * 2);
    memset(art, 0, sizeof art);
    build_art(art, 7, 1234567, 1, 2, 2, 5, over5);
    writefile(root, "data/oversize.art", art, 132 + 1024 + 8 * 28 + 8 * 5);
    writefile(root, "data/short.art", art, 3);
    writefile(root, "modules/Arcanum/good.art", art, 3); /* shadowed by data */
    const unsigned char mes[] =
        "banner\n{1}{secret-one}\n{1}{sound}{secret-two}\n{2}{\x80}\n{3}{x}{y}{z}\n{no}{skip}\n";
    writefile(root, "data/table.mes", mes, sizeof mes - 1);
    uint8_t pro[400] = {0};
    wr32(pro, 0x00000077); /* version 0x77 (D-057): accepted header */
    pro[4] = pro[5] = 255; /* prototype */
    wr32(pro + 52, 5);     /* objectType = 5 (Weapon), 16 B bitmap, 287 B body = 359 B total */
    writefile(root, "data/proto/exact.pro", pro, 359);
    writefile(root, "modules/Arcanum/proto/exact.pro", pro, 360);
    writefile(root, "data/proto/trailing.pro", pro, 360);
    pro[67] = 1;           /* bit 88 set in bitmap -> (5,88):1; cut body -> truncation */
    writefile(root, "data/proto/unknown.pro", pro, 72);
    pro[67] = 0;
    pro[56] = 1;           /* bit 0 set in bitmap; cut body -> truncation */
    writefile(root, "data/proto/truncated.pro", pro, 72);
    pro[56] = 0;
    pro[62] = 1;           /* bit 48 set in bitmap -> (5,48):1 */
    pro[76] = 2;           /* bit 1 Int64 presence byte = 2 -> invalid_length */
    writefile(root, "data/proto/invalid.pro", pro, 359);
    pro[62] = pro[76] = 0;
    wr32(pro, 0x01000077); /* bad_header: low byte 0x77 but full word != 0x00000077 (D-057) */
    writefile(root, "data/proto/version.pro", pro, 359);
    EXPECT(run(tool, root, "all", "") == 0);
    unsigned lines = 0;
    for (char *p = output; *p; p++)
        lines += *p == '\n';
    EXPECT(lines == 24);
    has("files=5 byte_accounting_mismatches=1");
    /* D-117: trailing.art opens as static_lenient, so arc_art_open does not fail with -9 (EDIRS).
     * Only short.art fails arc_art_open (-2 ETRUNC). trailing.art still has no closing k (-5 ECODEC). */
    has("-7:0,-8:0,-9:0} files=5 byte_accounting_mismatches=1 parse_failures=1");
    /* B-076: Static/non-Static mismatch split + per-Static closing-k histogram.
     * trailing.art (good.art + 1 byte) now has NO closing k (static_mismatch=1,
     * key 0); good/rle/oversize each close at k=8. */
    has("static_mismatch=1 nonstatic_mismatch=0 "
        "static_closing_k={n=4,min=0,max=8,mean=6.000,0:1,8:3,distinct=2}");
    has("rotationCount={n=4,min=7,max=8,mean=7.500,7:2,8:2,distinct=2}");
    has("palette_slots={n=4,min=1,max=1,mean=1.000,1:4,distinct=1}");
    has("raw=9 rle=8 oversized=8");
    has("paletteData1_slot0={n=4,min=private,max=private,distinct=2");
    has("files=1 entries=4 non_M1_errors=0");
    has("accepted=4 dropped=2");
    has("tokens={n=4,min=2,max=4,mean=2.750,2:2,3:1,4:1,distinct=3}");
    has("max_line_bytes={n=1,min=22,max=22");
    has("high_bytes_per_file={n=1,min=1,max=1");
    has("duplicate_indices_per_file={n=1,min=1,max=1");
    has("files=6 loose_copies=7 shadowed_copies=1 loose_data_proto_copies=6");
    has("flags_low3={n=4,min=1,max=1");
    has("frameRate={n=4,min=8,max=8");
    has("width={n=25,min=2,max=2");   /* D-117: trailing.art opens as lenient (1 raw frame), 3 OK files x 8 + 1 = 25 */
    has("height={n=25,min=2,max=2");
    has("bitmap_bytes={n=6,min=16,max=16");
    has("is_prototype={n=6,min=1,max=1");
    has("field_presence={n=3");
    has("file_bytes={n=6,min=72,max=360");
    has("16777335:1");
    has("exact=1 trailing=1 unknown_bit=0 truncation=2 invalid_length=1 bad_header=1 other=0");
    has("(5,88):1");
    has("(5,48):1");
    has("padding2={n=12,min=private,max=private,distinct=1,zero=12}");
    EXPECT(!strstr(output, "secret"));
    EXPECT(!strstr(output, "1234567"));
    EXPECT(run(tool, root, "art", "--all-layers") == 0);
    has("files=6 byte_accounting_mismatches=1");
    EXPECT(run(tool, root, "pro", "--all-layers") == 0);
    has("files=7 loose_copies=7");
    has("exact=1 trailing=2");
    EXPECT(run(tool, root, "bad", "") != 0);

    /* Large synthetic MES drives external merge (>4096 keys), max line length,
     * and a duplicate group much larger than an input sorting run. */
    char p[2048];
    snprintf(p, sizeof p, "%s/data/large.mes", root);
    FILE *f = fopen(p, "wb");
    if (!f)
        return 2;
    for (unsigned i = 0; i < 9000; i++)
        fputs("{9}{x}\n", f);
    fclose(f);
    EXPECT(run(tool, root, "mes", "") == 0);
    has("2:9002");
    has("files=2 entries=9004");
    for (unsigned i = 0; i < 25; i++) {
        char name[64];
        snprintf(name, sizeof name, "data/fail%02u.art", i);
        writefile(root, name, art, 3);
    }
    EXPECT(run(tool, root, "art", "") == 0);
    EXPECT(!strstr(output, "paths=["));
    char cmd[4096];
    snprintf(cmd, sizeof cmd, "\"%s\" census all /nonexistent-census-install >/dev/null 2>&1",
             tool);
    EXPECT(system(cmd) != 0);

    /* B-064 regression (CodeRabbit): an invalid object type (bitmap span 0,
     * recorded as ERANGE on the objectType check) must NOT also raise a false
     * truncation on the bitmap check. Isolated install to keep aggregates
     * independent of the shared fixture above. */
    char iroot[2048];
    snprintf(iroot, sizeof iroot, "%s/invtype", root);
    mkdir(iroot, 0755);
    md(iroot, "data");
    md(iroot, "data/proto");
    uint8_t ipro[72] = {0};
    wr32(ipro, 0x00000077);    /* version 0x77 (valid): bad_header here is the type */
    ipro[4] = ipro[5] = 255;   /* prototype marker   */
    wr32(ipro + 52, 99);       /* objectType 99 -> bitmap(t) == 0 (invalid) */
    writefile(iroot, "data/proto/badtype.pro", ipro, 72);
    EXPECT(run(tool, iroot, "pro", "") == 0);
    has("objectType={n=1,min=99,max=99,mean=99.000,99:1,distinct=1}");
    has("check 3: pro failures=1 errors={-1:0,-2:0,-3:1,-4:0,-5:0,-6:0,-7:0,-8:0,-9:0}");
    has("check 4: pro failures=0 errors={-1:0,-2:0,-3:0,-4:0,-5:0,-6:0,-7:0,-8:0,-9:0} "
        "bitmap_bytes={n=0,min=0,max=0,mean=0.000,distinct=0}");

    /* B-068: Aggregate probe mode (--probe and probe kinds) */
    EXPECT(run(tool, root, "probe", "") == 0);
    has("probe art: files=");
    has("probe art: oversized_frames=");
    has("probe art: static_k_gt_1");
    has("probe art: static_lenient=1");
    has("probe art: decode_check lenient_frames_total=1 lenient_frames_decode_ok=1 lenient_frames_decode_fail=0");
    has("probe mes: files=");
    has("probe mes: lines_over_1024=");
    has("probe mes: duplicates");
    has("probe pro: records=");
    has("probe pro: record_pad_class");
    has("probe pro: objectid_paddings");
    EXPECT(!strstr(output, "paths=["));
    EXPECT(!strstr(output, "data/"));
    EXPECT(!strstr(output, "data\\"));
    EXPECT(!strstr(output, "table.mes"));
    EXPECT(!strstr(output, "good.art"));
    EXPECT(!strstr(output, "exact.pro"));

    EXPECT(run(tool, root, "all", "--probe") == 0);
    has("probe art: files=");
    has("probe mes: files=");
    has("probe pro: records=");

    EXPECT(run(tool, root, "probe-art", "") == 0);
    has("probe art: files=");
    EXPECT(!strstr(output, "probe mes:"));
    EXPECT(!strstr(output, "probe pro:"));

    EXPECT(run(tool, root, "probe-mes", "") == 0);
    has("probe mes: files=");
    EXPECT(!strstr(output, "probe art:"));
    EXPECT(!strstr(output, "probe pro:"));

    EXPECT(run(tool, root, "probe-pro", "") == 0);
    has("probe pro: records=");
    EXPECT(!strstr(output, "probe art:"));
    EXPECT(!strstr(output, "probe mes:"));

    /* PR #64 review finding: histogram packing in census.c must not collide or
     * corrupt when version >= 10^9 or frame_count >= 10^6. */
    char wroot[2048];
    snprintf(wroot, sizeof wroot, "%s/wide_keys", root);
    mkdir(wroot, 0755);
    md(wroot, "data");
    md(wroot, "data/proto");

    /* ART with frameCount >= 10^6 (1000000). Static header with no closing k
     * must retain closing_k=0 and frame_count=1000000, not corrupt into closing_k=1. */
    uint8_t wide_art[132] = {0};
    wr32(wide_art + 0, 1);        /* Static */
    wr32(wide_art + 4, 8);        /* frameRate */
    wr32(wide_art + 32, 1000000); /* frameCount >= 10^6 */
    writefile(wroot, "data/wide.art", wide_art, sizeof wide_art);

    /* PRO with version >= 10^9 (0xFFFFFFFF = 4294967295) and pad_class ARC_PRO_PAD_HEADER_NONZERO (1)
     * (protoId all-zero, objectId pad nonzero at offset 30).
     * Must retain version 4294967295 and pad_class proto_zero_obj_nonzero,
     * not corrupt into unknown pad class or corrupt version. */
    uint8_t wide_pro[72] = {0};
    wr32(wide_pro, 0xFFFFFFFF);   /* version 0xFFFFFFFF >= 10^9 */
    wide_pro[30] = 1;             /* objectId pad nonzero -> ARC_PRO_PAD_HEADER_NONZERO */
    writefile(wroot, "data/proto/wide.pro", wide_pro, sizeof wide_pro);

    /* PRO with version >= 10^9 (0xFFFFFFFF) and pad_class ARC_PRO_PAD_ALL_ZERO (0). */
    uint8_t wide_pro_zero[72] = {0};
    wr32(wide_pro_zero, 0xFFFFFFFF);
    writefile(wroot, "data/proto/wide_zero.pro", wide_pro_zero, sizeof wide_pro_zero);

    EXPECT(run(tool, wroot, "probe-art", "") == 0);
    has("cross_tab closing_k vs frameCount (closing_k,frameCount=count): (0,1000000)=1");
    EXPECT(!strstr(output, "(1,0)="));

    EXPECT(run(tool, wroot, "probe-pro", "") == 0);
    has("(4294967295,all_zero)=1");
    has("(4294967295,proto_zero_obj_nonzero)=1");
    EXPECT(!strstr(output, "unknown"));
    EXPECT(!strstr(output, "(294967295,"));

    /* B-094 fix1: census check 8 sees present HANDLE properties. */
    char hroot[2048];
    snprintf(hroot, sizeof hroot, "%s/handle_census", root);
    mkdir(hroot, 0755);
    md(hroot, "data");
    md(hroot, "data/proto");

    /* Create a Scenery (type 3) prototype with a present HANDLE property at bit 65.
     * Header: version 0x77 (4B), protoId BLOCKED (24B), objectId (24B), type 3 (4B).
     * Bitmap: 12 bytes (zeros).
     * Common bits 0..35 absent (111 bytes).
     * Bit 64: Int32 0 (4 bytes).
     * Bit 65: Handle present=1 (1B) + ObjectID (24B with pad2=0, pad4=0x12345678).
     * Bit 66..67: Int32 0 (4B each = 8B).
     * Bit 68..69: SAR absent=0 (1B each = 2B).
     * Total = 56 + 12 + 111 + 4 + 25 + 8 + 2 = 218 bytes.
     */
    uint8_t hpro[250] = {0};
    wr32(hpro, 0x00000077);
    hpro[4] = hpro[5] = 255; /* prototype marker */
    wr32(hpro + 52, 3);      /* objectType = 3 (Scenery) */
    /* bitmap is 12 bytes at hpro + 56, left as all 0 */
    size_t hoff = 68;
    for (uint32_t b = 0; b <= 35; b++) {
        if (b == 1 || (b >= 5 && b <= 7) || (b >= 15 && b <= 17) ||
            b == 30 || b == 31 || b == 34 || b == 35) {
            hpro[hoff++] = 0; /* presence = 0 */
        } else {
            wr32(hpro + hoff, 0);
            hoff += 4;
        }
    }
    /* Scenery bit 64: Int32 scalar (4B) */
    wr32(hpro + hoff, 0);
    hoff += 4;
    /* Scenery bit 65: HANDLE (1B presence=1 + 24B ObjectID) */
    hpro[hoff++] = 1; /* present */
    hpro[hoff] = 1; hpro[hoff + 1] = 0; /* oidType = 1 */
    wr32(hpro + hoff + 4, 0x12345678);  /* pad4 != 0 */
    hoff += 24;
    /* Scenery bits 66, 67: Int32 scalars (4B each) */
    wr32(hpro + hoff, 0); hoff += 4;
    wr32(hpro + hoff, 0); hoff += 4;
    /* Scenery bits 68, 69: SARs absent (1B each) */
    hpro[hoff++] = 0;
    hpro[hoff++] = 0;

    writefile(hroot, "data/proto/handle.pro", hpro, hoff);
    EXPECT(run(tool, hroot, "pro", "") == 0);
    has("exact=1");
    /* Check 8 inspects 3 OIDs: protoId (all zero), objectId (all zero), and handle (pad4 != 0) */
    has("check 8: pro failures=0");
    has("padding2={n=3,min=private,max=private,distinct=1,zero=3}");
    has("padding4={n=3,");
    has("oidType={n=3,");

    /* B-102 (b): decode check with first frame 0x0 then non-empty frame, plus oversized check 7 failure tracking */
    char droot[2048];
    snprintf(droot, sizeof droot, "%s/decode_b102", root);
    mkdir(droot, 0755);
    md(droot, "data");

    /* Build an ART file with frameCount = 2:
     * Frame 0: 0x0 (w=0, h=0, ds=0)
     * Frame 1: 2x2 (w=2, h=2, ds=4, raw pixels)
     */
    uint8_t zero_first_art[2048] = {0};
    wr32(zero_first_art + 0, 1);  /* Static */
    wr32(zero_first_art + 4, 8);  /* frameRate */
    wr32(zero_first_art + 8, 8);  /* rotationCount */
    wr32(zero_first_art + 12, 1); /* palette_id[0] = 1 */
    wr32(zero_first_art + 32, 2); /* frameCount = 2 */
    for (unsigned d = 0; d < 8; d++) {
        wr32(zero_first_art + 68 + 4 * d, 4); /* total ds per direction = 0 + 4 = 4 */
    }
    size_t doff = 132 + 1024; /* past header and palette */
    for (unsigned d = 0; d < 8; d++) {
        /* frame 0: 0x0 */
        wr32(zero_first_art + doff, 0);
        wr32(zero_first_art + doff + 4, 0);
        wr32(zero_first_art + doff + 8, 0);
        doff += 28;
        /* frame 1: 2x2, ds=4 */
        wr32(zero_first_art + doff, 2);
        wr32(zero_first_art + doff + 4, 2);
        wr32(zero_first_art + doff + 8, 4);
        doff += 28;
    }
    for (unsigned d = 0; d < 8; d++) {
        zero_first_art[doff++] = 1;
        zero_first_art[doff++] = 2;
        zero_first_art[doff++] = 3;
        zero_first_art[doff++] = 4;
    }
    writefile(droot, "data/zero_first.art", zero_first_art, doff);

    /* Build an ART file with frameCount = 1, oversized (check 7):
     * Frame 0: 2x2 (px = 4), but data_size = 5
     */
    uint8_t over_art[2048] = {0};
    wr32(over_art + 0, 1);  /* Static */
    wr32(over_art + 4, 8);
    wr32(over_art + 8, 8);
    wr32(over_art + 12, 1);
    wr32(over_art + 32, 1); /* frameCount = 1 */
    for (unsigned d = 0; d < 8; d++) {
        wr32(over_art + 68 + 4 * d, 5);
    }
    size_t ooff = 132 + 1024;
    for (unsigned d = 0; d < 8; d++) {
        wr32(over_art + ooff, 2);
        wr32(over_art + ooff + 4, 2);
        wr32(over_art + ooff + 8, 5); /* data_size 5 > px 4 -> check 7 oversized */
        ooff += 28;
    }
    for (unsigned d = 0; d < 8; d++) {
        for (int b = 0; b < 5; b++) {
            over_art[ooff++] = 1;
        }
    }
    writefile(droot, "data/oversized.art", over_art, ooff);

    EXPECT(run(tool, droot, "probe-art", "") == 0);
    has("closing_frames_total=24");
    has("closing_frames_decode_ok=16");
    has("closing_frames_decode_fail=8");
    has("closing_fail_oversized=8");

    /* Part B: All census subcommands on synthetic install assert stdout+stderr
     * contain no '/', '\\', '.art', '.sec', '.mes', '.dat' and none of the
     * synthetic file names. */
    char synth_root[1024];
    snprintf(synth_root, sizeof synth_root, "%s/synth_b102", root);
    EXPECT(build_synthetic_install(synth_root) == 0);

    static const char *subcmds[] = {
        "art",
        "mes",
        "pro",
        "all",
        "probe",
        "probe-art",
        "probe-mes",
        "probe-pro",
        "sec",
        "mob",
        "map",
        "scr",
        "dlg",
        "save",
        "probe-scrlink",
        "probe-objfail",
        "mapload",
        "tilebits",
        "objart",
        "render",
        "render --objects",
    };

    static const char *forbidden[] = {
        "/",
        "\\",
        ".art",
        ".sec",
        ".mes",
        ".dat",
        "drt0bse0a",
        "facade0",
        "door_oakD1",
        "door_oak01",
        "tilename",
        "facadename",
        "portal",
        "map.prp",
        "terrain.tdf",
        "0.sec",
    };

    char out_path[1024];
    snprintf(out_path, sizeof out_path, "%s/subcmd_out.txt", root);

    for (size_t i = 0; i < sizeof subcmds / sizeof subcmds[0]; i++) {
        char cmd[8192];
        snprintf(cmd, sizeof cmd, "\"%s\" census %s \"%s\" > \"%s\" 2>&1",
                 tool, subcmds[i], synth_root, out_path);
        int rc = system(cmd);
        EXPECT(rc == 0);

        FILE *f = fopen(out_path, "rb");
        EXPECT(f != NULL);
        if (!f) { continue; }
        char buf[65536];
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = '\0';
        fclose(f);

        for (size_t j = 0; j < sizeof forbidden / sizeof forbidden[0]; j++) {
            if (strstr(buf, forbidden[j]) != NULL) {
                fprintf(stderr, "census %s output contained forbidden string '%s':\n%s\n",
                        subcmds[i], forbidden[j], buf);
                failures++;
            }
        }
    }

    printf("fmt_census: %s\n", failures ? "FAILED" : "OK");
    return failures ? 1 : 0;
}
