/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SEC reader tests (SA-05 §10 T-SEC-1..4 + T-KEY-1 + edge/fuzz).
 * All byte buffers are invented; no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/mapkey.h"
#include "fmt/sec.h"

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
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bi16(buf *x, int16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)((uint16_t)v >> 8)); }
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }
static void bi64(buf *x, int64_t v) { for (int i = 0; i < 8; i++) { bu8(x, (uint8_t)((uint64_t)v >> (8 * i))); } }

/* 4096 tile words (row-major), any pattern. */
static void put_tiles(buf *x) { for (unsigned i = 0; i < 4096; i++) { bu32(x, 1); } }

/* A 48-byte light: objHandle=-1, tileLoc=(Y<<32)|X, flags, art, r,b,g. */
static void put_light(buf *x, uint32_t X, uint32_t Y, uint32_t flags)
{
    bi64(x, -1);                               /* objHandle */
    bi64(x, (int64_t)(((uint64_t)Y << 32) | X));/* tileLoc */
    bi32(x, 0); bi32(x, 0);                    /* offsetX/Y */
    bu32(x, flags);
    bu32(x, 0x1234);                           /* artId */
    bu8(x, 9); bu8(x, 7); bu8(x, 5); bu8(x, 0);/* r, b, g, pad */
    bu32(x, 0); bi32(x, 0); bi32(x, 0);        /* tint, palette, reserved */
}

/* An instance object with an explicit version word: protoId A (#proto), objectId
 * GUID, objectType 0 Wall, propCollectionItems present, empty 12-byte bitmap.
 * 70 bytes. SEC/MOB accept both 0x08 and 0x77 (B-075). */
static void put_instance_v(buf *x, int32_t proto, uint32_t version)
{
    bu32(x, version);
    bu8(x, 1); bu8(x, 0); bzeros(x, 6); bi32(x, proto); bzeros(x, 12);   /* protoId A */
    bu8(x, 2); bu8(x, 0); bzeros(x, 6); bi32(x, 0); bzeros(x, 12);       /* objectId GUID */
    bu32(x, 0);                                 /* objectType Wall */
    bi16(x, 1);                                 /* propCollectionItems */
    bzeros(x, 12);                              /* empty bitmap */
}
static void put_instance(buf *x, int32_t proto) { put_instance_v(x, proto, 0x00000008); }

static void t_sec_1(void)   /* minimal NO_INFO sector */
{
    buf x = {0};
    bu32(&x, 0);                /* light count 0 */
    put_tiles(&x);              /* 16384 */
    bu32(&x, 1);                /* roof flag != 0 => no roofs */
    bi32(&x, ARC_SEC_VER_NO_INFO);
    bi32(&x, 0);                /* object count at EOF = 0 */

    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(s && arc_sec_result(s) == ARC_SEC_OK);
    EXPECT(arc_sec_light_count(s) == 0);
    EXPECT(arc_sec_version(s) == ARC_SEC_VER_NO_INFO);
    EXPECT(!arc_sec_has_roofs(s));
    EXPECT(!arc_sec_has_blockmask(s));
    EXPECT(arc_sec_declared_object_count(s) == 0);
    EXPECT(arc_sec_object_count(s) == 0);
    EXPECT(arc_sec_accounting_ok(s));
    EXPECT(arc_sec_has_tiles(s));
    EXPECT(arc_sec_tile(s, 0, 0) == 1);
    arc_sec_free(s);
    free(x.b);
}

/* A sector truncated before the §3.2 tile block must not expose tiles: the
 * four-byte 0xFFFFFFFF fixture claims a huge light list and stops in §3.1, so
 * tiles_off is never validated. arc_sec_has_tiles must be 0 and arc_sec_tile
 * must return 0 for every tile so the census counts no tile bits for it. */
static void t_sec_no_tile_block(void)
{
    buf x = {0};
    bu32(&x, 0xFFFFFFFFu);      /* light count overruns the file -> TRUNCATED in §3.1 */

    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_ETRUNC);
    EXPECT(s && arc_sec_result(s) == ARC_SEC_TRUNCATED);
    EXPECT(!arc_sec_has_tiles(s));
    size_t bits = 0;
    for (unsigned ty = 0; ty < ARC_SEC_SIDE; ty++) {
        for (unsigned tx = 0; tx < ARC_SEC_SIDE; tx++) {
            uint32_t t = arc_sec_tile(s, tx, ty);
            EXPECT(t == 0);
            for (int b = 0; b < 32; b++) { bits += (t >> b) & 1u; }
        }
    }
    EXPECT(bits == 0);          /* contributes nothing to any MS-TILEBITS counter */
    arc_sec_free(s);
    free(x.b);
}

/* A sector with a zero roof flag but no roof payload (truncated right after the
 * §3.3 flag) must not expose roofs: has_roofs stays 0 and arc_sec_roof returns 0
 * for every index instead of handing back the first tile word as roof data. */
static void t_sec_zero_roof_flag_no_payload(void)
{
    buf x = {0};
    bu32(&x, 0);                /* light count 0 */
    put_tiles(&x);              /* 16384 (validated tile block) */
    bu32(&x, 0);                /* roof flag 0 => claims roofs, but no payload */

    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_ETRUNC);
    EXPECT(s && arc_sec_result(s) == ARC_SEC_TRUNCATED);
    EXPECT(arc_sec_has_tiles(s) && arc_sec_tile(s, 0, 0) == 1);
    EXPECT(!arc_sec_has_roofs(s));
    EXPECT(arc_sec_roof(s, 0) == 0);        /* not the first tile word */
    EXPECT(arc_sec_roof(s, 1) == 0);
    arc_sec_free(s);
    free(x.b);
}

static void t_sec_2(void)   /* one light, roofs, FULL, blocked mask */
{
    buf x = {0};
    bu32(&x, 1);                /* light count 1 */
    put_light(&x, 5, 3, ARC_SEC_LF_OUTDOOR);
    put_tiles(&x);
    bu32(&x, 0);                /* roof flag 0 => roofs present */
    for (unsigned i = 0; i < 256; i++) { bu32(&x, 0xABCD0000u + i); }  /* 1024 roof */
    bi32(&x, ARC_SEC_VER_FULL);
    bi32(&x, 0);                /* tile-script count 0 */
    bzeros(&x, 12);             /* sector script (all-zero) */
    bzeros(&x, ARC_SEC_0003_SIZE);  /* townmap/sound block (24 B) */
    /* blocked mask: 512 bytes with tile i = 3*64+5 = 197 set */
    {
        uint8_t mask[512] = {0};
        unsigned idx = 3 * 64 + 5;
        mask[idx >> 3] |= (uint8_t)(1u << (idx & 7));
        bput(&x, mask, sizeof mask);
    }
    bi32(&x, 0);                /* object count 0 */

    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(s && arc_sec_result(s) == ARC_SEC_OK);
    EXPECT(arc_sec_version(s) == ARC_SEC_VER_FULL);
    EXPECT(arc_sec_light_count(s) == 1);
    arc_sec_light light;
    EXPECT(arc_sec_light_at(s, 0, &light) == ARC_FMT_OK);
    EXPECT((uint32_t)(light.tile_loc & 0xFFFFFFFF) == 5 && (uint32_t)(light.tile_loc >> 32) == 3);
    EXPECT(light.flags == ARC_SEC_LF_OUTDOOR);
    EXPECT(light.obj_handle == -1 && light.r == 9 && light.b == 7 && light.g == 5);
    EXPECT(arc_sec_has_roofs(s) && arc_sec_roof(s, 0) == 0xABCD0000u);
    EXPECT(arc_sec_has_block0003(s) && arc_sec_has_sector_script(s));
    EXPECT(arc_sec_has_blockmask(s));
    EXPECT(arc_sec_blocked(s, 5, 3) == 1);
    EXPECT(arc_sec_blocked(s, 6, 3) == 0);
    EXPECT(arc_sec_object_count(s) == 0 && arc_sec_accounting_ok(s));
    arc_sec_free(s);
    free(x.b);
}

static void t_sec_3(void)   /* object list + trailing count */
{
    buf x = {0};
    bu32(&x, 0);                /* lights 0 */
    put_tiles(&x);
    bu32(&x, 1);                /* no roofs */
    bi32(&x, ARC_SEC_VER_NO_INFO);
    put_instance(&x, 100);
    put_instance(&x, 101);
    bi32(&x, 2);                /* object count 2 */

    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(s && arc_sec_declared_object_count(s) == 2);
    EXPECT(arc_sec_object_count(s) == 2);
    EXPECT(arc_sec_accounting_ok(s));
    EXPECT(arc_sec_resync_count(s) == 0);
    arc_obj o;
    EXPECT(arc_sec_object_at(s, 0, &o) == ARC_FMT_OK && !o.is_prototype && o.prop_collection_items == 1);
    EXPECT(arc_sec_object_at(s, 1, &o) == ARC_FMT_OK && !o.is_prototype);
    arc_sec_free(s);
    free(x.b);
}

/* B-075: an object list of 0x77 instances (the dominant real-install case —
 * ~95% of SEC objects are 0x77, §13) parses cleanly in the fast path, closing
 * whole-file accounting with no resync. On the old 0x08-only reader every 0x77
 * object was a bad_header: the walk could not advance, so failed=2 and
 * accounting failed. */
static void t_sec_0x77_object_list(void)
{
    buf x = {0};
    bu32(&x, 0); put_tiles(&x); bu32(&x, 1); bi32(&x, ARC_SEC_VER_NO_INFO);
    put_instance_v(&x, 100, 0x00000077);
    put_instance_v(&x, 101, 0x00000077);
    bi32(&x, 2);                /* declared object count 2 */

    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(s && arc_sec_object_count(s) == 2);
    EXPECT(arc_sec_declared_object_count(s) == 2);
    EXPECT(arc_sec_failed_object_count(s) == 0);   /* old reader: 2 */
    EXPECT(arc_sec_accounting_ok(s));              /* old reader: false */
    EXPECT(arc_sec_resync_count(s) == 0);
    arc_obj o;
    EXPECT(arc_sec_object_at(s, 0, &o) == ARC_FMT_OK && o.version == 0x00000077 && o.outcome == ARC_PRO_OK);
    EXPECT(arc_sec_object_at(s, 1, &o) == ARC_FMT_OK && o.version == 0x00000077 && !o.is_prototype);
    arc_sec_free(s);
    free(x.b);
}

static void t_sec_4(void)   /* object resync over padding (MS-OBJPAD) */
{
    buf x = {0};
    bu32(&x, 0);
    put_tiles(&x);
    bu32(&x, 1);
    bi32(&x, ARC_SEC_VER_NO_INFO);
    put_instance(&x, 100);
    bzeros(&x, 3);              /* 3 stray padding bytes between records */
    put_instance(&x, 101);
    bi32(&x, 2);

    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(s && arc_sec_object_count(s) == 2);      /* both recovered */
    EXPECT(arc_sec_declared_object_count(s) == 2);
    EXPECT(arc_sec_resync_count(s) == 1 && arc_sec_gap_bytes(s) == 3);
    arc_sec_free(s);
    free(x.b);
}

/* A sector whose single object is undecodable must still be RECORDED (not
 * dropped) so the census can flag it (SA-05 §11 check 8). */
static void t_sec_failed_objects(void)
{
    /* (a) one object with an unknown property bit (bit 70 on Scenery, not in the
     * default resolver): the header is valid 0x08 but the body stops -> UNKNOWN_BIT. */
    {
        buf x = {0};
        bu32(&x, 0); put_tiles(&x); bu32(&x, 1); bi32(&x, ARC_SEC_VER_NO_INFO);
        bi32(&x, 0x00000008);                               /* version */
        bu8(&x, 1); bu8(&x, 0); bzeros(&x, 6); bi32(&x, 7); bzeros(&x, 12); /* protoId A */
        bu8(&x, 2); bu8(&x, 0); bzeros(&x, 6); bi32(&x, 0); bzeros(&x, 12); /* objectId */
        bu32(&x, 3);                                        /* objectType Scenery */
        bi16(&x, 1);                                        /* propCollectionItems */
        uint8_t bm[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0x40, 0, 0, 0 }; /* bit 70 set (unknown) */
        bput(&x, bm, 12);
        bi32(&x, 1);                                        /* declared count 1 */

        arc_sec *s = NULL;
        EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
        EXPECT(s && arc_sec_object_count(s) == 1);          /* recorded, not dropped */
        EXPECT(arc_sec_failed_object_count(s) == 1);
        EXPECT(arc_sec_unknown_bit_stops(s) == 1);
        EXPECT(!arc_sec_accounting_ok(s));                  /* not a clean decode */
        arc_obj o;
        arc_sec_object_at(s, 0, &o);
        EXPECT(o.version == 0x00000008 && o.outcome == ARC_PRO_UNKNOWN_BIT && o.stopped_bit == 70);
        arc_sec_free(s);
        free(x.b);
    }
    /* (b) a WELL-FORMED arcanum-ce 0x77 instance object now parses CLEANLY
     * (B-075): the SEC/MOB object reader accepts both 0x08 and 0x77 version
     * words. The old 0x08-only policy rejected this as bad_header and recorded it
     * as a failed object, so this case fails on the old code. */
    {
        buf x = {0};
        bu32(&x, 0); put_tiles(&x); bu32(&x, 1); bi32(&x, ARC_SEC_VER_NO_INFO);
        put_instance_v(&x, 100, 0x00000077);                /* 0x77 instance object */
        bi32(&x, 1);                                        /* declared count 1 */

        arc_sec *s = NULL;
        EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
        EXPECT(s && arc_sec_object_count(s) == 1);
        EXPECT(arc_sec_failed_object_count(s) == 0);        /* clean, not an anomaly */
        EXPECT(arc_sec_accounting_ok(s));
        arc_obj o;
        EXPECT(arc_sec_object_at(s, 0, &o) == ARC_FMT_OK);
        EXPECT(o.version == 0x00000077 && o.outcome == ARC_PRO_OK && !o.is_prototype);
        arc_sec_free(s);
        free(x.b);
    }
}

/* Resync must also STOP on anomaly candidates that sit AFTER inter-record
 * padding — a truncated 0x77 record, a bad-objectType 0x08 header, or a
 * truncated 0x08 header — so each is recorded/flagged instead of being stepped
 * over as padding (SA-05 §5 / §11 check 8; Codex PR#31 finding 1). */
static void put_sec_prefix(buf *x)
{
    bu32(x, 0);                 /* lights 0 */
    put_tiles(x);               /* 16384 */
    bu32(x, 1);                 /* no roofs */
    bi32(x, ARC_SEC_VER_NO_INFO);
}

static void t_sec_resync_anomalies(void)
{
    /* (1) clean instance, padding, then a TRUNCATED 0x77 record (version word
     * accepted under B-075, but the body runs off the end). It is still a real
     * object attempt, so resync stops on it and it is recorded/flagged. */
    {
        buf x = {0};
        put_sec_prefix(&x);
        put_instance(&x, 100);          /* clean, recorded in the fast path    */
        bzeros(&x, 4);                  /* inter-record padding BEFORE anomaly  */
        bi32(&x, 0x00000077);           /* accepted version word, body cut short*/
        bzeros(&x, 52);                 /* header-ish run (propColl truncated)  */
        bi32(&x, 2);                    /* declared count 2                     */

        arc_sec *s = NULL;
        EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
        EXPECT(s && arc_sec_object_count(s) == 2);      /* clean + anomaly both kept */
        EXPECT(arc_sec_declared_object_count(s) == 2);
        EXPECT(arc_sec_failed_object_count(s) == 1);    /* the 0x77 anomaly flagged  */
        EXPECT(arc_sec_resync_count(s) >= 1);
        arc_obj o;
        arc_sec_object_at(s, 1, &o);            /* re-parse flags the anomaly */
        EXPECT(o.version == 0x00000077 && o.outcome == ARC_PRO_TRUNCATED);
        arc_sec_free(s);
        free(x.b);
    }
    /* (2) clean instance, padding, then a 0x08 header with a bad objectType. */
    {
        buf x = {0};
        put_sec_prefix(&x);
        put_instance(&x, 100);
        bzeros(&x, 4);                  /* padding BEFORE anomaly               */
        bi32(&x, 0x00000008);           /* retail version                       */
        bu8(&x, 1); bu8(&x, 0); bzeros(&x, 6); bi32(&x, 7); bzeros(&x, 12); /* protoId A */
        bu8(&x, 2); bu8(&x, 0); bzeros(&x, 6); bi32(&x, 0); bzeros(&x, 12); /* objectId  */
        bu32(&x, 99);                   /* objectType out of range 0..17        */
        bi32(&x, 2);                    /* declared count 2                     */

        arc_sec *s = NULL;
        EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
        EXPECT(s && arc_sec_object_count(s) == 2);
        EXPECT(arc_sec_failed_object_count(s) == 1);
        EXPECT(arc_sec_resync_count(s) >= 1);
        arc_obj o;
        arc_sec_object_at(s, 1, &o);
        EXPECT(o.version == 0x00000008 && o.object_type == 99 && o.outcome == ARC_PRO_BAD_HEADER);
        arc_sec_free(s);
        free(x.b);
    }
    /* (3) clean instance, padding, then a TRUNCATED 0x08 header at EOF. */
    {
        buf x = {0};
        put_sec_prefix(&x);
        put_instance(&x, 100);
        bzeros(&x, 4);                  /* padding BEFORE anomaly               */
        bi32(&x, 0x00000008);           /* retail version, header cut short     */
        bzeros(&x, 10);                 /* < full header -> TRUNCATED           */
        bi32(&x, 2);                    /* declared count 2                     */

        arc_sec *s = NULL;
        EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
        EXPECT(s && arc_sec_object_count(s) == 2);
        EXPECT(arc_sec_failed_object_count(s) == 1);
        EXPECT(arc_sec_resync_count(s) >= 1);
        arc_obj o;
        arc_sec_object_at(s, 1, &o);
        EXPECT(o.version == 0x00000008 && o.outcome == ARC_PRO_TRUNCATED);
        arc_sec_free(s);
        free(x.b);
    }
}

static void t_key_1(void)   /* sector key / tile-location round-trip (§4) */
{
    EXPECT(arc_loc_make(5, 3) == (((uint64_t)3 << 32) | 5));
    EXPECT(arc_loc_x(arc_loc_make(5, 3)) == 5 && arc_loc_y(arc_loc_make(5, 3)) == 3);
    /* tile (130,70) -> sector (2,1) -> key (1<<26)|2 */
    EXPECT(arc_tile_to_sector(130) == 2 && arc_tile_to_sector(70) == 1);
    uint64_t key = arc_sector_key_from_tile(130, 70);
    EXPECT(key == (((uint64_t)1 << 26) | 2));
    uint32_t sx = 0, sy = 0;
    arc_sector_key_unpack(key, &sx, &sy);
    EXPECT(sx == 2 && sy == 1);
    char path[128];
    EXPECT(arc_map_sector_path_tile("maps\\town", 130, 70, path, sizeof path) == 0);
    EXPECT(strcmp(path, "maps\\town\\67108866.sec") == 0);   /* (1<<26)|2 = 67108866 */
}

static void t_bad_version(void)
{
    buf x = {0};
    bu32(&x, 0);
    put_tiles(&x);
    bu32(&x, 1);
    bi32(&x, 0x00AA0005);       /* out of range 0..4 */
    bi32(&x, 0);
    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_EMAGIC);
    EXPECT(s && arc_sec_result(s) == ARC_SEC_BAD_VERSION);
    arc_sec_free(s);
    free(x.b);
}

static void t_truncation(void)
{
    buf x = {0};
    bu32(&x, 0); put_tiles(&x); bu32(&x, 1); bi32(&x, ARC_SEC_VER_NO_INFO); bi32(&x, 0);
    for (size_t cut = 0; cut < x.n; cut += 101) {   /* sample prefixes (16 KB file) */
        arc_sec *s = NULL;
        arc_sec_parse(x.b, cut, NULL, NULL, &s);    /* must not crash */
        arc_sec_free(s);
    }
    free(x.b);
}

static void t_sec_roof_and_info(void)
{
    buf x = {0};
    bu32(&x, 0);
    put_tiles(&x);
    bu32(&x, 0); /* roof flag 0 => roofs present */
    for (unsigned ry = 0; ry < 16; ry++) {
        for (unsigned rx = 0; rx < 16; rx++) {
            uint32_t aid = (rx == 3 && ry == 2) ? 0xA0100001u : 0xFFFFFFFFu;
            bu32(&x, aid);
        }
    }
    bi32(&x, ARC_SEC_VER_FULL);
    bi32(&x, 0); /* tile-script count 0 */
    bzeros(&x, 12); /* sector script */
    bi32(&x, 7);   /* townmap_info */
    bi32(&x, -15); /* aptitude_adj */
    bi32(&x, 3);   /* light_scheme_idx */
    bu32(&x, 0x12u); /* sound_flags */
    bi32(&x, 4);   /* music_scheme_idx */
    bi32(&x, -1);  /* ambient_scheme_idx */
    bzeros(&x, 512); /* blockmask */
    bi32(&x, 0); /* object count */

    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x.b, x.n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(arc_sec_roof_at(s, 12, 8) == 0xA0100001u);
    EXPECT(arc_sec_roof_at(s, 15, 11) == 0xA0100001u);
    EXPECT(arc_sec_roof_at(s, 16, 8) == 0xFFFFFFFFu);
    EXPECT(arc_sec_roof_at(s, 64, 0) == 0xFFFFFFFFu);

    arc_sec_info info;
    EXPECT(arc_sec_get_info(s, &info) == ARC_FMT_OK);
    EXPECT(info.townmap_info == 7);
    EXPECT(info.aptitude_adj == -15);
    EXPECT(info.light_scheme_idx == 3);
    EXPECT(info.sound_flags == 0x12u);
    EXPECT(info.music_scheme_idx == 4);
    EXPECT(info.ambient_scheme_idx == -1);
    arc_sec_free(s);
    free(x.b);
}

static void fuzz(void)
{
    uint32_t seed = 0x5ec0u;
    uint8_t b[512];
    for (int it = 0; it < 20000; it++) {
        size_t n = seed % sizeof b;
        for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); }
        arc_sec *s = NULL;
        arc_sec_parse(b, n, NULL, NULL, &s);
        arc_sec_free(s);
    }
}

int main(void)
{
    t_sec_1();
    t_sec_no_tile_block();
    t_sec_zero_roof_flag_no_payload();
    t_sec_2();
    t_sec_3();
    t_sec_0x77_object_list();
    t_sec_4();
    t_sec_failed_objects();
    t_sec_resync_anomalies();
    t_key_1();
    t_bad_version();
    t_truncation();
    t_sec_roof_and_info();
    fuzz();
    if (fails) { printf("test_fmt_sec: %d FAILED\n", fails); return 1; }
    printf("test_fmt_sec: OK\n");
    return 0;
}
