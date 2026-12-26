/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-17 save-container reader tests (fmt-save.md §15 T-SAVE/T-GSI/T-MD/T-MDY/
 * T-DATA2/T-COOP + edge/fuzz). All byte buffers are invented; no game data
 * (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/save.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v>>8), (uint8_t)(v>>16), (uint8_t)(v>>24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bi64(buf *x, int64_t v) { bu32(x, (uint32_t)(uint64_t)v); bu32(x, (uint32_t)((uint64_t)v >> 32)); }
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bi16(buf *x, int16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)((uint16_t)v >> 8)); }
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }
static void bname(buf *x, const char *s) { bi32(x, (int32_t)strlen(s)); bput(x, s, strlen(s)); }

static void put_objectid(buf *x, int16_t oid_type, int32_t a)
{
    bu8(x, (uint8_t)oid_type); bu8(x, (uint8_t)((uint16_t)oid_type >> 8));
    bzeros(x, 6);
    bi32(x, a);
    bzeros(x, 12);
}

/* An instance object BODY (everything after the version dword): protoId,
 * objectId, objectType=0 (12-byte bitmap), propColl, bitmap with bit 1 set
 * (Int64 LOCATION), then the Int64 value (Y<<32)|X. Mirrors T-MOB-1. */
static void put_obj_body_loc(buf *x, int32_t px, int32_t py)
{
    put_objectid(x, 1, 100);        /* protoId: A, proto #100 (instance) */
    put_objectid(x, 2, 0);          /* objectId: GUID */
    bu32(x, 0);                     /* objectType 0 -> 12-byte bitmap */
    bi16(x, 3);                     /* propCollectionItems */
    uint8_t bitmap[12] = { 0x02, 0 };   /* bit 1 */
    bput(x, bitmap, 12);
    bu8(x, 1); bi32(x, px); bi32(x, py);   /* Int64 present: low=X high=Y */
}

/* A whole contiguous mob object: version + body. */
static void put_mob(buf *x, uint32_t version, int32_t px, int32_t py)
{
    bu32(x, version);
    put_obj_body_loc(x, px, py);
}

/* ------------------------------------------------------------------ TFAI --- */

/* T-SAVE-1 — empty index. */
static void t_save_1(void)
{
    buf ix = {0};
    bu32(&ix, ARC_TFAI_EOF);
    arc_tfai *t = NULL;
    EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_OK);
    EXPECT(t && arc_tfai_file_count(t) == 0);
    EXPECT(arc_tfai_total_size(t) == 0);
    EXPECT(arc_tfaf_check(t, 0) == ARC_FMT_OK);
    arc_tfai_free(t);
    free(ix.b);
}

/* T-SAVE-2 — single File round-trip (index re-emit is byte-identical). */
static void t_save_2(void)
{
    buf ix = {0};
    bu32(&ix, ARC_TFAI_FILE); bname(&ix, "data.sav"); bi32(&ix, 4);
    bu32(&ix, ARC_TFAI_EOF);
    uint8_t tfaf[4] = { 0xDE, 0xAD, 0xBE, 0xEF };

    arc_tfai *t = NULL;
    EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_OK);
    EXPECT(t && arc_tfai_file_count(t) == 1);
    const arc_tfai_entry *f = arc_tfai_file_at(t, 0);
    EXPECT(f && f->offset == 0 && f->size == 4);
    EXPECT(strcmp(f->path, "data.sav") == 0);
    EXPECT(arc_tfaf_check(t, 4) == ARC_FMT_OK);
    const uint8_t *p = NULL; size_t pl = 0;
    EXPECT(arc_tfaf_extract(f, tfaf, 4, &p, &pl) == ARC_FMT_OK);
    EXPECT(pl == 4 && memcmp(p, tfaf, 4) == 0);

    uint8_t *re = NULL; size_t rn = 0;
    EXPECT(arc_tfai_write(t, &re, &rn) == ARC_FMT_OK);
    EXPECT(rn == ix.n && memcmp(re, ix.b, ix.n) == 0);   /* byte-for-byte */
    free(re);
    arc_tfai_free(t);
    free(ix.b);
}

/* Build the exact §14 nested index + blob. */
static void build_s14(buf *ix, buf *tf)
{
    bu32(ix, ARC_TFAI_FILE); bname(ix, "data.sav"); bi32(ix, 8);
    bu32(ix, ARC_TFAI_DIR);  bname(ix, "maps");
    bu32(ix, ARC_TFAI_DIR);  bname(ix, "Test");
    bu32(ix, ARC_TFAI_FILE); bname(ix, "Anim.dat"); bi32(ix, 4);
    bu32(ix, ARC_TFAI_DIREND);
    bu32(ix, ARC_TFAI_DIREND);
    bu32(ix, ARC_TFAI_EOF);
    for (int i = 0; i < 8; i++) { bu8(tf, (uint8_t)i); }     /* data.sav 8B */
    for (int i = 0; i < 4; i++) { bu8(tf, (uint8_t)(0x2a + i)); } /* Anim.dat 4B */
}

/* T-SAVE-3 — the §14 nested fixture. */
static void t_save_3(void)
{
    buf ix = {0}, tf = {0};
    build_s14(&ix, &tf);
    arc_tfai *t = NULL;
    EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_OK);
    EXPECT(t && arc_tfai_file_count(t) == 2);
    const arc_tfai_entry *f0 = arc_tfai_file_at(t, 0), *f1 = arc_tfai_file_at(t, 1);
    EXPECT(f0 && f0->offset == 0 && f0->size == 8 && strcmp(f0->path, "data.sav") == 0);
    EXPECT(f1 && f1->offset == 8 && f1->size == 4 && strcmp(f1->path, "maps/Test/Anim.dat") == 0);
    EXPECT(arc_tfai_total_size(t) == 12);
    EXPECT(arc_tfaf_check(t, tf.n) == ARC_FMT_OK && tf.n == 12);
    /* both directory scopes close; a File inside depth 2. */
    EXPECT(f1->depth == 2);
    /* index re-emit reproduces the stream. */
    uint8_t *re = NULL; size_t rn = 0;
    EXPECT(arc_tfai_write(t, &re, &rn) == ARC_FMT_OK);
    EXPECT(rn == ix.n && memcmp(re, ix.b, ix.n) == 0);
    free(re);
    arc_tfai_free(t);
    free(ix.b); free(tf.b);
}

/* T-SAVE-4 — tfaf/tfai size-mismatch is a clean error. */
static void t_save_4(void)
{
    buf ix = {0}, tf = {0};
    build_s14(&ix, &tf);
    arc_tfai *t = NULL;
    EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_OK);
    EXPECT(arc_tfaf_check(t, 11) == ARC_FMT_ETRUNC);
    EXPECT(arc_tfaf_check(t, 13) == ARC_FMT_ETRUNC);
    /* extraction of the 2nd payload against a short blob must not over-read. */
    const arc_tfai_entry *f1 = arc_tfai_file_at(t, 1);
    const uint8_t *p = NULL; size_t pl = 0;
    EXPECT(arc_tfaf_extract(f1, tf.b, 11, &p, &pl) == ARC_FMT_ETRUNC);
    arc_tfai_free(t);
    free(ix.b); free(tf.b);
}

/* T-SAVE-5 — truncated index (mid-name, unclosed Directory, bad tag). */
static void t_save_5(void)
{
    /* (a) ends mid-name */
    {
        buf ix = {0};
        bu32(&ix, ARC_TFAI_FILE); bi32(&ix, 8); bput(&ix, "dat", 3); /* name cut */
        arc_tfai *t = NULL;
        EXPECT(arc_tfai_parse(ix.b, ix.n, &t) != ARC_FMT_OK);
        arc_tfai_free(t); free(ix.b);
    }
    /* (b) unclosed Directory (no DirEnd/EOF) */
    {
        buf ix = {0};
        bu32(&ix, ARC_TFAI_DIR); bname(&ix, "maps");
        arc_tfai *t = NULL;
        EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_ETRUNC);
        arc_tfai_free(t); free(ix.b);
    }
    /* (c) Directory closed but EOF missing */
    {
        buf ix = {0};
        bu32(&ix, ARC_TFAI_DIR); bname(&ix, "maps"); bu32(&ix, ARC_TFAI_DIREND);
        arc_tfai *t = NULL;
        EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_ETRUNC);
        arc_tfai_free(t); free(ix.b);
    }
    /* (d) stray DirEnd with no open Directory */
    {
        buf ix = {0};
        bu32(&ix, ARC_TFAI_DIREND);
        arc_tfai *t = NULL;
        EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_ERANGE);
        arc_tfai_free(t); free(ix.b);
    }
    /* (e) unknown tag */
    {
        buf ix = {0};
        bu32(&ix, 99);
        arc_tfai *t = NULL;
        EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_ERANGE);
        arc_tfai_free(t); free(ix.b);
    }
    /* (f) negative File size */
    {
        buf ix = {0};
        bu32(&ix, ARC_TFAI_FILE); bname(&ix, "x"); bi32(&ix, -1);
        bu32(&ix, ARC_TFAI_EOF);
        arc_tfai *t = NULL;
        EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_ERANGE);
        arc_tfai_free(t); free(ix.b);
    }
}

/* Trailing bytes after EndOfFile are recorded, not failed. */
static void t_save_trailing(void)
{
    buf ix = {0};
    bu32(&ix, ARC_TFAI_FILE); bname(&ix, "test.dat"); bi32(&ix, 0);
    bu32(&ix, ARC_TFAI_EOF);
    bu8(&ix, 0xDE); bu8(&ix, 0xAD); bu8(&ix, 0xBE); bu8(&ix, 0xEF);  /* 4 trailing bytes */

    arc_tfai *t = NULL;
    EXPECT(arc_tfai_parse(ix.b, ix.n, &t) == ARC_FMT_OK);
    EXPECT(t && arc_tfai_trailing_bytes(t) == 4);
    EXPECT(arc_tfai_file_count(t) == 1);
    arc_tfai_free(t);

    EXPECT(arc_tfai_trailing_bytes(NULL) == 0);

    /* Clean index without trailing bytes reports 0 */
    buf ix_clean = {0};
    bu32(&ix_clean, ARC_TFAI_EOF);
    arc_tfai *t_clean = NULL;
    EXPECT(arc_tfai_parse(ix_clean.b, ix_clean.n, &t_clean) == ARC_FMT_OK);
    EXPECT(t_clean && arc_tfai_trailing_bytes(t_clean) == 0);
    arc_tfai_free(t_clean);

    free(ix.b);
    free(ix_clean.b);
}

/* ------------------------------------------------------------------- GSI --- */

/* T-GSI-1 — header decode. */
static void t_gsi_1(void)
{
    buf g = {0};
    bi32(&g, 0);                       /* version */
    bname(&g, "Arcanum");              /* module_name */
    bname(&g, "Arronax");              /* leader_name */
    bi32(&g, 5);                       /* map_id */
    bi32(&g, 2);                       /* game_time_days */
    bi32(&g, 36000000);                /* game_time_ms */
    bi32(&g, 12);                      /* leader_portrait_id */
    bi32(&g, 7);                       /* leader_level */
    bi64(&g, ((int64_t)3 << 32) | 5);  /* leader_loc (Y=3,X=5) */
    bi32(&g, 1);                       /* story_state */
    bname(&g, "Tarant - before the gala");

    arc_gsi gsi;
    EXPECT(arc_gsi_parse(g.b, g.n, &gsi) == ARC_FMT_OK);
    EXPECT(gsi.version == 0 && gsi.version_ok);
    EXPECT(gsi.module_name.len == 7 && memcmp(gsi.module_name.ptr, "Arcanum", 7) == 0);
    EXPECT(gsi.leader_name.len == 7 && memcmp(gsi.leader_name.ptr, "Arronax", 7) == 0);
    EXPECT(gsi.map_id == 5 && gsi.game_time_days == 2 && gsi.game_time_ms == 36000000);
    EXPECT(gsi.leader_portrait_id == 12 && gsi.leader_level == 7 && gsi.story_state == 1);
    uint32_t x, y; arc_gsi_loc_unpack(gsi.leader_loc, &x, &y);
    EXPECT(x == 5 && y == 3);
    EXPECT(gsi.display_name.len == 24);
    EXPECT(gsi.consumed == g.n);
    free(g.b);

    /* empty display_name (len 0, no bytes) parses. */
    buf g2 = {0};
    bi32(&g2, 0); bname(&g2, "Arcanum"); bname(&g2, "PC");
    bi32(&g2, 0); bi32(&g2, 0); bi32(&g2, 0); bi32(&g2, 0); bi32(&g2, 0);
    bi64(&g2, 0); bi32(&g2, 0); bi32(&g2, 0);   /* display_name len 0 */
    arc_gsi gsi2;
    EXPECT(arc_gsi_parse(g2.b, g2.n, &gsi2) == ARC_FMT_OK);
    EXPECT(gsi2.display_name.len == 0);
    free(g2.b);

    /* cp1252 high byte in a name is accepted, not rejected. */
    buf g3 = {0};
    bi32(&g3, 0); bname(&g3, "Arcanum"); bname(&g3, "PC");
    bi32(&g3, 0); bi32(&g3, 0); bi32(&g3, 0); bi32(&g3, 0); bi32(&g3, 0);
    bi64(&g3, 0); bi32(&g3, 0);
    bi32(&g3, 3); bu8(&g3, 'a'); bu8(&g3, 0x96); bu8(&g3, 'b');  /* en-dash 0x96 */
    arc_gsi gsi3;
    EXPECT(arc_gsi_parse(g3.b, g3.n, &gsi3) == ARC_FMT_OK);
    EXPECT(gsi3.display_name.len == 3 && (uint8_t)gsi3.display_name.ptr[1] == 0x96);
    free(g3.b);

    /* a version != 0 is flagged, not rejected. */
    buf g4 = {0};
    bi32(&g4, 7); bname(&g4, "Arcanum"); bname(&g4, "PC");
    bi32(&g4, 0); bi32(&g4, 0); bi32(&g4, 0); bi32(&g4, 0); bi32(&g4, 0);
    bi64(&g4, 0); bi32(&g4, 0); bi32(&g4, 0);
    arc_gsi gsi4;
    EXPECT(arc_gsi_parse(g4.b, g4.n, &gsi4) == ARC_FMT_OK);
    EXPECT(gsi4.version == 7 && !gsi4.version_ok);
    free(g4.b);

    /* truncation anywhere is a clean error. */
    buf g5 = {0};
    bi32(&g5, 0); bname(&g5, "Arcanum");
    for (size_t cut = 0; cut < g5.n; cut++) {
        arc_gsi gt;
        EXPECT(arc_gsi_parse(g5.b, cut, &gt) != ARC_FMT_OK);
    }
    free(g5.b);
}

/* --------------------------------------------------------- classification --- */

static void t_classify(void)
{
    EXPECT(arc_save_classify("modules/Arcanum/maps/Shrouded Hills/0.sec") == ARC_SAVE_MAPSTATE);
    EXPECT(arc_save_classify("modules\\Arcanum\\maps\\Tarant\\mobile.mdy") == ARC_SAVE_MAPSTATE);
    EXPECT(arc_save_classify("mes/dialog123.mes") == ARC_SAVE_MES);
    EXPECT(arc_save_classify("foo/bar.TMF") == ARC_SAVE_TMF);
    EXPECT(arc_save_classify("data.sav") == ARC_SAVE_DATASAV);
    EXPECT(arc_save_classify("Data2.SAV") == ARC_SAVE_DATA2SAV);
    EXPECT(arc_save_classify("coop.sav") == ARC_SAVE_RAW);     /* §11: Raw */
    EXPECT(arc_save_classify("modules/Arcanum/maps/Tarant/Anim.dat") == ARC_SAVE_MAPSTATE);
    EXPECT(arc_save_classify("something.dat") == ARC_SAVE_RAW);
    /* too few segments / wrong seg names are not map state. */
    EXPECT(arc_save_classify("maps/Tarant/0.sec") == ARC_SAVE_RAW);
    EXPECT(arc_save_classify("modules/Arcanum/scripts/x/y.foo") == ARC_SAVE_RAW);
}

/* -------------------------------------------------------------- mobile.md --- */

/* T-MD-1 — one static-diff record (+ a 2nd after it + a bad END). */
static void t_md_1(void)
{
    buf md = {0};
    /* record 1 */
    put_objectid(&md, 2, 0x1111);      /* object_id (24B) */
    buf body = {0};
    put_obj_body_loc(&body, 5, 3);
    bu32(&md, 0x00000008);             /* version (also header[0]) */
    bu32(&md, ARC_SAVE_MD_START);
    bput(&md, body.b, body.n);
    bu32(&md, ARC_SAVE_MD_END);
    /* record 2 (identical shape, 0x77 version) */
    put_objectid(&md, 2, 0x2222);
    bu32(&md, 0x00000077);
    bu32(&md, ARC_SAVE_MD_START);
    bput(&md, body.b, body.n);
    bu32(&md, ARC_SAVE_MD_END);

    arc_save_md *m = NULL;
    EXPECT(arc_save_md_parse(md.b, md.n, NULL, NULL, &m) == ARC_FMT_OK);
    EXPECT(m && arc_save_md_ok(m) && arc_save_md_count(m) == 2);
    arc_save_md_record r0, r1;
    EXPECT(arc_save_md_record_at(m, 0, &r0) == ARC_FMT_OK);
    EXPECT(r0.version == 0x00000008 && r0.object_id.raw[8] == 0x11);
    EXPECT(!r0.is_prototype && r0.object_type == 0 && r0.prop_count == 1);
    EXPECT(r0.obj_outcome == ARC_PRO_OK);
    EXPECT(arc_save_md_record_at(m, 1, &r1) == ARC_FMT_OK);
    EXPECT(r1.version == 0x00000077);
    EXPECT(arc_save_md_consumed(m) == md.n);
    arc_save_md_free(m);

    /* a wrong END is a clean error, no over-read. */
    buf bad = {0};
    put_objectid(&bad, 2, 0x3333);
    bu32(&bad, 0x00000008);
    bu32(&bad, ARC_SAVE_MD_START);
    bput(&bad, body.b, body.n);
    bu32(&bad, 0xDEADBEEFu);           /* wrong END */
    arc_save_md *mb = NULL;
    EXPECT(arc_save_md_parse(bad.b, bad.n, NULL, NULL, &mb) != ARC_FMT_OK);
    EXPECT(mb && !arc_save_md_ok(mb));
    arc_save_md_free(mb);

    /* a wrong START is a clean error. */
    buf bad2 = {0};
    put_objectid(&bad2, 2, 0x4444);
    bu32(&bad2, 0x00000008);
    bu32(&bad2, 0x00000000);           /* wrong START */
    bput(&bad2, body.b, body.n);
    arc_save_md *mb2 = NULL;
    EXPECT(arc_save_md_parse(bad2.b, bad2.n, NULL, NULL, &mb2) != ARC_FMT_OK);
    arc_save_md_free(mb2);

    free(md.b); free(bad.b); free(bad2.b); free(body.b);
}

/* truncation at every cut of a single md record is a clean error. */
static void t_md_trunc(void)
{
    buf body = {0}; put_obj_body_loc(&body, 1, 2);
    buf md = {0};
    put_objectid(&md, 2, 1);
    bu32(&md, 0x00000008); bu32(&md, ARC_SAVE_MD_START);
    bput(&md, body.b, body.n); bu32(&md, ARC_SAVE_MD_END);
    /* cut 0 is a valid empty mobile.md (0 diffs); every mid-record cut errors. */
    for (size_t cut = 1; cut < md.n; cut++) {
        arc_save_md *m = NULL;
        EXPECT(arc_save_md_parse(md.b, cut, NULL, NULL, &m) != ARC_FMT_OK);
        arc_save_md_free(m);
    }
    free(md.b); free(body.b);
}

/* Synthetic mobile.md of many (2000) small records: verifies in-place parsing,
 * count/ok/consumed, and that arc_save_md_bytes() remains byte-identical. */
static void t_md_many(void)
{
    buf md = {0};
    buf body = {0};
    put_obj_body_loc(&body, 1, 2);

    const size_t count = 2000;
    for (size_t i = 0; i < count; i++) {
        put_objectid(&md, 2, (int32_t)(0x1000 + i));
        bu32(&md, (i % 2 == 0) ? 0x00000008 : 0x00000077);
        bu32(&md, ARC_SAVE_MD_START);
        bput(&md, body.b, body.n);
        bu32(&md, ARC_SAVE_MD_END);
    }

    arc_save_md *m = NULL;
    EXPECT(arc_save_md_parse(md.b, md.n, NULL, NULL, &m) == ARC_FMT_OK);
    EXPECT(m != NULL);
    EXPECT(arc_save_md_ok(m));
    EXPECT(arc_save_md_count(m) == count);
    EXPECT(arc_save_md_consumed(m) == md.n);

    size_t out_len = 0;
    const uint8_t *bytes = arc_save_md_bytes(m, &out_len);
    EXPECT(bytes != NULL);
    EXPECT(out_len == md.n);
    EXPECT(memcmp(bytes, md.b, md.n) == 0);

    /* Verify sample records */
    arc_save_md_record r;
    EXPECT(arc_save_md_record_at(m, 0, &r) == ARC_FMT_OK);
    EXPECT(r.version == 0x00000008 && r.obj_outcome == ARC_PRO_OK);
    EXPECT(arc_save_md_record_at(m, 1000, &r) == ARC_FMT_OK);
    EXPECT(r.version == 0x00000008 && r.obj_outcome == ARC_PRO_OK);
    EXPECT(arc_save_md_record_at(m, count - 1, &r) == ARC_FMT_OK);
    EXPECT(r.version == 0x00000077 && r.obj_outcome == ARC_PRO_OK);

    arc_save_md_free(m);
    free(md.b);
    free(body.b);
}

/* ------------------------------------------------------------- mobile.mdy --- */

/* T-MDY-1 — dynamic mob + skipped sentinel + opaque V2 tail. */
static void t_mdy_1(void)
{
    buf mdy = {0};
    bu32(&mdy, ARC_SAVE_MDY_SKIP);     /* 0xFFFFFFFF skipped */
    put_mob(&mdy, 0x00000077, 9, 4);   /* one dynamic object */
    /* a following V2-ish record (12-byte magic + payload) kept verbatim. */
    size_t tail_at = mdy.n;
    uint8_t v2[16] = { 0x56,0x32,0x4d,0x59, 1,0,0,0, 2,0,0,0, 0xAA,0xBB,0xCC,0xDD };
    bput(&mdy, v2, sizeof v2);

    arc_save_mdy *m = NULL;
    int rc = arc_save_mdy_parse(mdy.b, mdy.n, NULL, NULL, &m);
    EXPECT(rc == ARC_FMT_ECODEC);      /* tail present => "rest verbatim" */
    EXPECT(m && arc_save_mdy_count(m) == 1 && arc_save_mdy_skipped(m) == 1);
    arc_obj o;
    EXPECT(arc_save_mdy_object_at(m, 0, &o) == ARC_FMT_OK);
    EXPECT(o.version == 0x00000077 && o.object_type == 0 && o.prop_count == 1);
    size_t tl = 0;
    const uint8_t *t = arc_save_mdy_tail(m, &tl);
    EXPECT(tl == sizeof v2 && t && memcmp(t, mdy.b + tail_at, sizeof v2) == 0);
    /* ARC-33: a clean >= 12 B boundary block is only V2-CONSISTENT structure
     * (magic unknown, B-070) — never a proven party signal. */
    EXPECT(arc_save_mdy_tail_kind(m) == ARC_SAVE_MDY_TAIL_UNKNOWN);
    arc_save_mdy_free(m);
    free(mdy.b);

    /* a clean stream of only mob records consumes fully (no tail). */
    buf two = {0};
    put_mob(&two, 0x00000008, 1, 1);
    put_mob(&two, 0x00000077, 2, 2);
    arc_save_mdy *m2 = NULL;
    EXPECT(arc_save_mdy_parse(two.b, two.n, NULL, NULL, &m2) == ARC_FMT_OK);
    EXPECT(arc_save_mdy_count(m2) == 2);
    size_t z = 1; EXPECT(arc_save_mdy_tail(m2, &z) == NULL && z == 0);
    EXPECT(arc_save_mdy_tail_kind(m2) == ARC_SAVE_MDY_TAIL_NONE);
    arc_save_mdy_free(m2);
    free(two.b);

    /* ARC-33: a mid-record break (header matched, body truncated) leaves a
     * NON-EMPTY tail that is proven RESIDUE — parse damage, never a party
     * signal (the pre-ARC-33 gate treated any non-empty tail as one). */
    buf trunc = {0};
    put_mob(&trunc, 0x00000008, 1, 1); /* 79 B: full clean record          */
    put_mob(&trunc, 0x00000077, 2, 2); /* second record, cut inside body   */
    size_t full = trunc.n;
    trunc.n = full - 23;               /* keep version+ids+type+items+bitmap head */
    arc_save_mdy *m3 = NULL;
    EXPECT(arc_save_mdy_parse(trunc.b, trunc.n, NULL, NULL, &m3)
        == ARC_FMT_ECODEC);
    EXPECT(m3 && arc_save_mdy_count(m3) == 1);   /* first record survives */
    size_t r3 = 0;
    const uint8_t *p3 = arc_save_mdy_tail(m3, &r3);
    EXPECT(p3 && r3 == trunc.n - 79 && r3 > 0);
    EXPECT(arc_save_mdy_tail_kind(m3) == ARC_SAVE_MDY_TAIL_RESIDUE);
    arc_save_mdy_free(m3);
    free(trunc.b);

    /* ARC-33: a boundary remainder shorter than the documented 12-byte V2
     * magic cannot be a character record either — RESIDUE as well. */
    buf stub = {0};
    put_mob(&stub, 0x00000008, 4, 4);
    for (int i = 0; i < 5; i++) bu8(&stub, 0xEE);
    arc_save_mdy *m4 = NULL;
    EXPECT(arc_save_mdy_parse(stub.b, stub.n, NULL, NULL, &m4)
        == ARC_FMT_ECODEC);
    EXPECT(m4 && arc_save_mdy_count(m4) == 1);
    size_t r4 = 0;
    EXPECT(arc_save_mdy_tail(m4, &r4) && r4 == 5);
    EXPECT(arc_save_mdy_tail_kind(m4) == ARC_SAVE_MDY_TAIL_RESIDUE);
    arc_save_mdy_free(m4);
    free(stub.b);
}

/* ------------------------------------------------------------- data2.sav --- */

/* T-DATA2-1 — state/id pair table. */
static void t_data2_1(void)
{
    buf d = {0};
    for (int i = 0; i < 32; i++) {
        bi32(&d, (i % 34) - 1);        /* state in [-1,32] */
        bi32(&d, ARC_DATA2_ID_BASE + i);
    }
    arc_data2 v;
    EXPECT(arc_data2_open(d.b, d.n, &v) == ARC_FMT_OK);
    EXPECT(v.pair_count == 32 && v.trailing == 0);
    for (size_t i = 0; i < v.pair_count; i++) {
        arc_data2_pair p;
        EXPECT(arc_data2_pair_at(&v, i, &p) == ARC_FMT_OK);
        EXPECT(p.state >= -1 && p.state <= 32);
        EXPECT(p.id >= ARC_DATA2_ID_BASE && p.id < ARC_DATA2_ID_BASE + 10000);
    }
    free(d.b);

    /* trailing bytes are reported + preserved (not consumed as a pair). */
    buf d2 = {0};
    for (int i = 0; i < 32; i++) { bi32(&d2, 0); bi32(&d2, ARC_DATA2_ID_BASE); }
    bu8(&d2, 0xAB); bu8(&d2, 0xCD);
    arc_data2 v2;
    EXPECT(arc_data2_open(d2.b, d2.n, &v2) == ARC_FMT_OK);
    EXPECT(v2.pair_count == 32 && v2.trailing == 2);
    free(d2.b);

    /* < 32 pairs is rejected. */
    buf d3 = {0};
    for (int i = 0; i < 10; i++) { bi32(&d3, 0); bi32(&d3, ARC_DATA2_ID_BASE); }
    arc_data2 v3;
    EXPECT(arc_data2_open(d3.b, d3.n, &v3) == ARC_FMT_ETRUNC);
    free(d3.b);
}

/* --------------------------------------------------------------- data.sav --- */

static void t_datasav(void)
{
    buf d = {0};
    bi32(&d, 0); bi32(&d, 2);          /* header: {version?=0, rows?=2} */
    for (int r = 0; r < 2; r++) {
        bi32(&d, r * 10 + 0); bi32(&d, r * 10 + 1);
        bi32(&d, r * 10 + 2); bi32(&d, r * 10 + 3);
    }
    arc_datasav v;
    EXPECT(arc_datasav_open(d.b, d.n, &v) == ARC_FMT_OK);
    EXPECT(v.header0 == 0 && v.header1 == 2);
    EXPECT(v.row_count == 2 && v.trailing == 0);
    int32_t lane[4];
    EXPECT(arc_datasav_row(&v, 1, lane) == ARC_FMT_OK);
    EXPECT(lane[0] == 10 && lane[3] == 13);
    EXPECT(arc_datasav_row(&v, 2, lane) == ARC_FMT_ERANGE);
    free(d.b);

    /* < 8-byte header is truncated. */
    uint8_t tiny[4] = { 0, 0, 0, 0 };
    arc_datasav vt;
    EXPECT(arc_datasav_open(tiny, 4, &vt) == ARC_FMT_ETRUNC);

    /* a non-row remainder is reported. */
    buf d2 = {0};
    bi32(&d2, 0); bi32(&d2, 0); bi32(&d2, 1); bu8(&d2, 0xFF);  /* 8 + 4 + 1 */
    arc_datasav v2;
    EXPECT(arc_datasav_open(d2.b, d2.n, &v2) == ARC_FMT_OK);
    EXPECT(v2.row_count == 0 && v2.trailing == 5);
    free(d2.b);
}

/* ---------------------------------------------------------------- coop.sav --- */

/* T-COOP-1 — co-op sidecar (§11, D-060). */
static void t_coop_1(void)
{
    buf c = {0};
    bu32(&c, ARC_COOP_SAV_MAGIC);      /* 'C''O''O''P' */
    bu32(&c, ARC_COOP_SAV_VERSION);
    bu8(&c, 1); bu8(&c, 0); bu8(&c, 0); bu8(&c, 0);  /* enabled=1, p2_slot=0 */
    /* classifier keeps it Raw (unknown filename). */
    EXPECT(arc_save_classify("coop.sav") == ARC_SAVE_RAW);
    /* exact magic bytes in file order. */
    EXPECT(c.b[0] == 'C' && c.b[1] == 'O' && c.b[2] == 'O' && c.b[3] == 'P');
    arc_coop_sav cs;
    EXPECT(arc_coop_sav_parse(c.b, c.n, &cs) == ARC_FMT_OK);
    EXPECT(cs.magic == ARC_COOP_SAV_MAGIC && cs.version == 1);
    EXPECT(cs.coop_enabled == 1 && cs.p2_slot_index == 0);
    free(c.b);

    /* a wrong magic is rejected (a vanilla Raw payload is not a coop.sav). */
    uint8_t junk[12] = { 1,2,3,4, 1,0,0,0, 0,0,0,0 };
    arc_coop_sav cj;
    EXPECT(arc_coop_sav_parse(junk, 12, &cj) == ARC_FMT_EMAGIC);
    /* too short is truncated. */
    EXPECT(arc_coop_sav_parse(junk, 8, &cj) == ARC_FMT_ETRUNC);
}

/* -------------------------------------------------------------------- fuzz --- */

static void fuzz(void)
{
    uint32_t seed = 0x5a17u;
    uint8_t b[256];
    for (int it = 0; it < 30000; it++) {
        size_t n = seed % sizeof b;
        for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); }
        seed = seed * 1103515245u + 12345u;
        arc_tfai *t = NULL; arc_tfai_parse(b, n, &t); arc_tfai_free(t);
        arc_gsi g; arc_gsi_parse(b, n, &g);
        arc_save_md *m = NULL; arc_save_md_parse(b, n, NULL, NULL, &m); arc_save_md_free(m);
        arc_save_mdy *y = NULL; arc_save_mdy_parse(b, n, NULL, NULL, &y); arc_save_mdy_free(y);
        arc_datasav ds; arc_datasav_open(b, n, &ds);
        arc_data2 d2; arc_data2_open(b, n, &d2);
        arc_coop_sav cs; arc_coop_sav_parse(b, n, &cs);
    }
}

int main(void)
{
    t_save_1();
    t_save_2();
    t_save_3();
    t_save_4();
    t_save_5();
    t_save_trailing();
    t_gsi_1();
    t_classify();
    t_md_1();
    t_md_trunc();
    t_md_many();
    t_mdy_1();
    t_data2_1();
    t_datasav();
    t_coop_1();
    fuzz();
    if (fails) { printf("test_fmt_save: %d FAILED\n", fails); return 1; }
    printf("test_fmt_save: OK\n");
    return 0;
}
