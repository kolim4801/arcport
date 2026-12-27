/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-17 save-game slot coordinator tests (B-128 / D-133).
 *
 * Synthetic test fixtures only (no game assets, LEGAL §3 / D-025 / D-026).
 * Pure C11, integer-only, strict bounds checking, ASan/UBSan clean.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "coop/owned.h"
#include "fmt/fmt.h"
#include "fmt/save.h"
#include "game/quest.h"
#include "game/savestate.h"
#include "game/worldmap.h"

static int fails;
#define EXPECT(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

static char *test_strdup(const char *s)
{
    size_t len = strlen(s) + 1;
    char *p = (char *)malloc(len);
    if (p) memcpy(p, s, len);
    return p;
}

typedef struct { uint8_t *b; size_t n, cap; } tbuf;

static void bput(tbuf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) {
        x->cap = (x->n + n) * 2 + 128;
        x->b = realloc(x->b, x->cap);
    }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}

static void bu8(tbuf *x, uint8_t v) { bput(x, &v, 1); }
static void bi16(tbuf *x, int16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)((uint16_t)v >> 8)); }
static void bu32(tbuf *x, uint32_t v)
{
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    bput(x, t, 4);
}
static void bi32(tbuf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bi64(tbuf *x, int64_t v)
{
    bu32(x, (uint32_t)(uint64_t)v);
    bu32(x, (uint32_t)((uint64_t)v >> 32));
}
static void bzeros(tbuf *x, size_t n) { while (n--) bu8(x, 0); }
static void bpstr(tbuf *x, const char *s, size_t len)
{
    bi32(x, (int32_t)len);
    if (len > 0) {
        bput(x, s, len);
    }
}

static void put_min_gsi(tbuf *g)
{
    bi32(g, 0);
    bpstr(g, "Arcanum", 7);
    bpstr(g, "Hero", 4);
    bi32(g, 1);
    bi32(g, 1);
    bi32(g, 0);
    bi32(g, 0);
    bi32(g, 1);
    bi64(g, 0);
    bi32(g, 1);
    bpstr(g, "Test", 4);
}
static void bentry_file(tbuf *x, const char *name, int32_t sz)
{
    bu32(x, ARC_TFAI_FILE);
    bpstr(x, name, strlen(name));
    bi32(x, sz);
}
static void bentry_dir(tbuf *x, const char *name)
{
    bu32(x, ARC_TFAI_DIR);
    bpstr(x, name, strlen(name));
}
static void bentry_dirend(tbuf *x) { bu32(x, ARC_TFAI_DIREND); }
static void bentry_eof(tbuf *x) { bu32(x, ARC_TFAI_EOF); }

static void put_objectid(tbuf *x, int16_t oid_type, int32_t a)
{
    bu8(x, (uint8_t)oid_type); bu8(x, (uint8_t)((uint16_t)oid_type >> 8));
    bzeros(x, 6);
    bi32(x, a);
    bzeros(x, 12);
}

static void put_obj_body_loc(tbuf *x, int32_t px, int32_t py)
{
    put_objectid(x, 1, 100);
    put_objectid(x, 2, 0);
    bu32(x, 0);
    bi16(x, 3);
    uint8_t bitmap[12] = { 0x02, 0 };
    bput(x, bitmap, 12);
    bu8(x, 1); bi32(x, px); bi32(x, py);
}

static void put_md_object(tbuf *x, uint32_t object_type, uint64_t low_bitmap,
                          uint8_t high_bitmap, const int32_t *values)
{
    put_objectid(x, 1, 100);
    put_objectid(x, 2, 0);
    bu32(x, object_type);
    bi16(x, 3);
    uint8_t bits[12] = {0};
    for (uint32_t bit = 0; bit < 64; ++bit) {
        if (low_bitmap & (UINT64_C(1) << bit)) bits[bit / 8] |= (uint8_t)(1u << (bit % 8));
    }
    bits[8] = high_bitmap;
    bput(x, bits, sizeof bits);
    size_t vi = 0;
    for (uint32_t bit = 0; bit < 64; ++bit) {
        if (!(low_bitmap & (UINT64_C(1) << bit))) continue;
        if (bit == 1) {
            bu8(x, 1);
            bi32(x, values[vi++]);
            bi32(x, values[vi++]);
        } else {
            bi32(x, values[vi++]);
        }
    }
    if (high_bitmap & 1u) bi32(x, values[vi]);
}

static void test_savestate_added_regressions(void)
{
    arc_savestate st;
    arc_savestate_init(&st);
    tbuf md = {0};
    put_objectid(&md, 2, 0x1111);
    bu32(&md, 0x77); bu32(&md, ARC_SAVE_MD_START);
    const int32_t vals[] = { 123, 5, -3, 0x55, 87, 0x66 };
    put_md_object(&md, 1, (UINT64_C(1) << 0) | (UINT64_C(1) << 1) |
                  (UINT64_C(1) << 18) | (UINT64_C(1) << 26), 1u, vals);
    bu32(&md, ARC_SAVE_MD_END);
    put_objectid(&md, 2, 0x2222);
    bu32(&md, 0x77); bu32(&md, ARC_SAVE_MD_START);
    const int32_t loc_only[] = { 9, 10 };
    put_md_object(&md, 0, UINT64_C(1) << 1, 0, loc_only);
    bu32(&md, ARC_SAVE_MD_END);
    tbuf tfai = {0}, tfaf = {0};
    bentry_dir(&tfai, "modules"); bentry_dir(&tfai, "Arcanum");
    bentry_dir(&tfai, "maps"); bentry_dir(&tfai, "Test");
    bentry_file(&tfai, "mobile.md", (int32_t)md.n);
    bentry_dirend(&tfai); bentry_dirend(&tfai); bentry_dirend(&tfai);
    bentry_dirend(&tfai); bentry_eof(&tfai);
    bput(&tfaf, md.b, md.n);
    tbuf gsi = {0};
    put_min_gsi(&gsi);
    arc_savestate_load_req req = { .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai.b, .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b, .tfaf_len = tfaf.n, .force_single_player = 1 };
    EXPECT(arc_savestate_load(&st, &req) == ARC_SAVESTATE_OK);
    arc_save_md_diff diff[2];
    memset(diff, 0, sizeof diff);
    size_t count = 0;
    EXPECT(arc_savestate_extract_md_diffs(&st, NULL, diff, 2, &count, NULL)
        == ARC_SAVESTATE_OK);
    EXPECT(count == 2 && diff[0].has_current_aid == 1 && diff[0].current_aid == 123);
    EXPECT(diff[0].has_location == 1 && diff[0].tile_x == 5 && diff[0].tile_y == -3);
    EXPECT(diff[0].has_object_flags == 1 && diff[0].object_flags == 0x55);
    EXPECT(diff[0].has_hp_pts == 1 && diff[0].hp_pts == 87);
    EXPECT(diff[0].has_lock_flags == 1 && diff[0].lock_flags == 0x66);
    EXPECT(diff[1].has_location == 1 && diff[1].has_current_aid == 0 &&
           diff[1].has_object_flags == 0 && diff[1].has_hp_pts == 0 &&
           diff[1].has_lock_flags == 0);
    free(md.b); free(tfai.b); free(tfaf.b); free(gsi.b);
    arc_savestate_free(&st);

    arc_savestate original, merged;
    arc_savestate_init(&original);
    arc_savestate_init(&merged);
    const uint8_t fresh[] = { 0xF1, 0xF2 };
    const uint8_t old_session[] = { 0x01 };
    const uint8_t data[] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    const uint8_t mobile[] = { 4, 5, 6, 7 };
    const uint8_t mdy[] = { 8, 9, 10, 11 };
    const uint8_t te[] = { 12, 13 };
    const uint8_t anim[] = { 14, 15, 16 };
    const uint8_t guid[] = { 17, 18, 19, 20 };
    tbuf original_tfai = {0}, original_tfaf = {0};
    bentry_file(&original_tfai, "data.sav", (int32_t)sizeof data);
    bentry_file(&original_tfai, "arcport_session.sav", (int32_t)sizeof old_session);
    bentry_dir(&original_tfai, "modules"); bentry_dir(&original_tfai, "Arcanum");
    bentry_dir(&original_tfai, "maps"); bentry_dir(&original_tfai, "Test");
    bentry_file(&original_tfai, "mobile.md", (int32_t)sizeof mobile);
    bentry_file(&original_tfai, "mobile.mdy", (int32_t)sizeof mdy);
    bentry_file(&original_tfai, "TimeEvent.dat", (int32_t)sizeof te);
    bentry_file(&original_tfai, "Anim.dat", (int32_t)sizeof anim);
    bentry_dirend(&original_tfai); bentry_dirend(&original_tfai);
    bentry_dirend(&original_tfai); bentry_dirend(&original_tfai);
    bentry_eof(&original_tfai);
    bput(&original_tfaf, data, sizeof data);
    bput(&original_tfaf, old_session, sizeof old_session);
    bput(&original_tfaf, mobile, sizeof mobile);
    bput(&original_tfaf, mdy, sizeof mdy);
    bput(&original_tfaf, te, sizeof te);
    bput(&original_tfaf, anim, sizeof anim);
    tbuf original_gsi = {0};
    put_min_gsi(&original_gsi);
    arc_savestate_load_req original_req = { .origin = ARC_SAVESTATE_P1,
        .gsi_buf = original_gsi.b, .gsi_len = original_gsi.n,
        .tfai_buf = original_tfai.b, .tfai_len = original_tfai.n,
        .tfaf_buf = original_tfaf.b, .tfaf_len = original_tfaf.n,
        .force_single_player = 1 };
    EXPECT(arc_savestate_load(&original, &original_req) == ARC_SAVESTATE_OK);
    free(original_tfai.b); free(original_tfaf.b); free(original_gsi.b);
    original.guid_dat = malloc(sizeof guid);
    EXPECT(original.guid_dat != NULL);
    if (original.guid_dat) memcpy(original.guid_dat, guid, sizeof guid);
    original.guid_dat_len = sizeof guid;
    original.has_guid_dat = 1;
    arc_savestate_restore_plan orig_plan;
    EXPECT(arc_savestate_build_restore_plan(&original, NULL, &orig_plan) == ARC_SAVESTATE_OK);
    EXPECT(orig_plan.has_timeevent == 1 && orig_plan.timeevent_bytes == sizeof te &&
           orig_plan.has_anim == 1 && orig_plan.anim_bytes == sizeof anim);
    EXPECT(arc_savestate_put_file(&merged, "arcport_session.sav", fresh, sizeof fresh) == ARC_SAVESTATE_OK);
    EXPECT(arc_savestate_preserve_entries(&merged, &original) == ARC_SAVESTATE_OK);
    const struct { const char *path; const uint8_t *bytes; size_t len; } checks[] = {
        { "data.sav", data, sizeof data },
        { "modules/Arcanum/maps/Test/mobile.md", mobile, sizeof mobile },
        { "modules/Arcanum/maps/Test/mobile.mdy", mdy, sizeof mdy },
        { "modules/Arcanum/maps/Test/TimeEvent.dat", te, sizeof te },
        { "modules/Arcanum/maps/Test/Anim.dat", anim, sizeof anim },
    };
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; ++i) {
        const uint8_t *got = NULL; size_t got_len = 0;
        EXPECT(arc_savestate_find_file(&merged, checks[i].path, &got, &got_len) == ARC_SAVESTATE_OK);
        EXPECT(got_len == checks[i].len && memcmp(got, checks[i].bytes, got_len) == 0);
    }
    const uint8_t *got = NULL; size_t got_len = 0;
    EXPECT(arc_savestate_find_file(&merged, "arcport_session.sav", &got, &got_len) == ARC_SAVESTATE_OK);
    EXPECT(got_len == sizeof fresh && memcmp(got, fresh, sizeof fresh) == 0);
    EXPECT(merged.has_guid_dat && merged.guid_dat_len == sizeof guid &&
           memcmp(merged.guid_dat, guid, sizeof guid) == 0);

    const uint8_t lower[] = { 11 }, upper[] = { 22 };
    /* Load both case variants in one archive so the merge sees both destinations. */
    tbuf duptfai = {0}, duptfaf = {0}, dupgsi = {0};
    bentry_file(&duptfai, "dup.bin", 1); bentry_file(&duptfai, "DUP.BIN", 1); bentry_eof(&duptfai);
    bput(&duptfaf, lower, sizeof lower); bput(&duptfaf, upper, sizeof upper);
    put_min_gsi(&dupgsi);
    arc_savestate dupdst_loaded;
    arc_savestate_init(&dupdst_loaded);
    arc_savestate_load_req dup_req = { .origin = ARC_SAVESTATE_P1,
        .gsi_buf = dupgsi.b, .gsi_len = dupgsi.n, .tfai_buf = duptfai.b,
        .tfai_len = duptfai.n, .tfaf_buf = duptfaf.b, .tfaf_len = duptfaf.n,
        .force_single_player = 1 };
    EXPECT(arc_savestate_load(&dupdst_loaded, &dup_req) == ARC_SAVESTATE_OK);
    EXPECT(arc_savestate_preserve_entries(&dupdst_loaded, &original) == ARC_SAVESTATE_OK);
    int saw_lower = 0, saw_upper = 0;
    for (size_t i = 0; i < dupdst_loaded.entry_count; ++i) {
        arc_savestate_entry *e = &dupdst_loaded.entries[i];
        if (e->tag == ARC_TFAI_FILE && e->name && strcmp(e->name, "dup.bin") == 0)
            saw_lower = e->payload_len == sizeof lower && e->payload[0] == lower[0];
        if (e->tag == ARC_TFAI_FILE && e->name && strcmp(e->name, "DUP.BIN") == 0)
            saw_upper = e->payload_len == sizeof upper && e->payload[0] == upper[0];
    }
    EXPECT(saw_lower && saw_upper);
    tbuf sib_tfai = {0}, sib_tfaf = {0}, sib_gsi = {0};
    bentry_file(&sib_tfai, "mix.bin", (int32_t)sizeof lower);
    bentry_file(&sib_tfai, "MIX.BIN", (int32_t)sizeof upper);
    bentry_eof(&sib_tfai);
    bput(&sib_tfaf, lower, sizeof lower);
    bput(&sib_tfaf, upper, sizeof upper);
    put_min_gsi(&sib_gsi);
    arc_savestate sibsrc, sibdst;
    arc_savestate_init(&sibsrc); arc_savestate_init(&sibdst);
    arc_savestate_load_req sib_req = { .origin = ARC_SAVESTATE_P1,
        .gsi_buf = sib_gsi.b, .gsi_len = sib_gsi.n,
        .tfai_buf = sib_tfai.b, .tfai_len = sib_tfai.n,
        .tfaf_buf = sib_tfaf.b, .tfaf_len = sib_tfaf.n,
        .force_single_player = 1 };
    EXPECT(arc_savestate_load(&sibsrc, &sib_req) == ARC_SAVESTATE_OK);
    tbuf mix_tfai = {0}, mix_tfaf = {0};
    bentry_file(&mix_tfai, "mix.bin", (int32_t)sizeof lower);
    bentry_eof(&mix_tfai);
    bput(&mix_tfaf, lower, sizeof lower);
    arc_savestate_load_req mix_req = { .origin = ARC_SAVESTATE_P1,
        .gsi_buf = sib_gsi.b, .gsi_len = sib_gsi.n,
        .tfai_buf = mix_tfai.b, .tfai_len = mix_tfai.n,
        .tfaf_buf = mix_tfaf.b, .tfaf_len = mix_tfaf.n,
        .force_single_player = 1 };
    EXPECT(arc_savestate_load(&sibdst, &mix_req) == ARC_SAVESTATE_OK);
    EXPECT(arc_savestate_preserve_entries(&sibdst, &sibsrc) == ARC_SAVESTATE_OK);
    saw_lower = 0; saw_upper = 0;
    for (size_t i = 0; i < sibdst.entry_count; ++i) {
        arc_savestate_entry *e = &sibdst.entries[i];
        if (e->tag == ARC_TFAI_FILE && e->name && strcmp(e->name, "mix.bin") == 0)
            saw_lower = e->payload_len == sizeof lower && e->payload[0] == lower[0];
        if (e->tag == ARC_TFAI_FILE && e->name && strcmp(e->name, "MIX.BIN") == 0)
            saw_upper = e->payload_len == sizeof upper && e->payload[0] == upper[0];
    }
    EXPECT(saw_lower && saw_upper && sibdst.entry_count == 3);
    arc_savestate_free(&sibsrc); arc_savestate_free(&sibdst);
    free(sib_tfai.b); free(sib_tfaf.b); free(sib_gsi.b);
    free(mix_tfai.b); free(mix_tfaf.b);
    EXPECT(arc_savestate_find_file(&dupdst_loaded, "data.sav", &got, &got_len) == ARC_SAVESTATE_OK);
    free(duptfai.b); free(duptfaf.b); free(dupgsi.b);
    arc_savestate_free(&dupdst_loaded);
    arc_savestate_free(&original);
    arc_savestate_free(&merged);
}

/* ------------------------------------------------------------------------- *
 * Test 1: SV-ROUNDTRIP untouched round-trip byte-identical
 * ------------------------------------------------------------------------- */
static void test_untouched_roundtrip_byte_identical(void)
{
    /* 1. GSI with cp1252 0x96 en-dash */
    tbuf gsi = {0};
    bi32(&gsi, 0);
    bpstr(&gsi, "Arcanum", 7);
    bpstr(&gsi, "Hero", 4);
    bi32(&gsi, 5);
    bi32(&gsi, 2);
    bi32(&gsi, 36000000);
    bi32(&gsi, 12);
    bi32(&gsi, 7);
    bi64(&gsi, ((int64_t)3 << 32) | 5);
    bi32(&gsi, 1);
    const char disp[] = "Tarant \x96 before gala";
    bpstr(&gsi, disp, strlen(disp));

    /* 2. data.sav (40 B: 8-B header + two 16-B rows) */
    tbuf datasav = {0};
    bi32(&datasav, 0);
    bi32(&datasav, 2);
    for (int i = 0; i < 8; i++) {
        bi32(&datasav, (i + 1) * 111);
    }
    EXPECT(datasav.n == 40);

    /* 3. data2.sav (32 pairs [state, 50000+id] = 256 B) */
    tbuf data2sav = {0};
    for (int i = 0; i < 32; i++) {
        bi32(&data2sav, (i % 30) - 1);
        bi32(&data2sav, 50000 + i);
    }
    EXPECT(data2sav.n == 256);

    /* 4. dlg.mes */
    tbuf dlgmes = {0};
    bput(&dlgmes, "{1}{hello}", 10);

    /* 5. Anim.dat (12 B) */
    tbuf anim = {0};
    for (int i = 0; i < 12; i++) bu8(&anim, (uint8_t)(i + 1));
    EXPECT(anim.n == 12);

    /* 6. TimeEvent.dat (16 B) */
    tbuf timeevent = {0};
    for (int i = 0; i < 16; i++) bu8(&timeevent, (uint8_t)(i + 0x20));
    EXPECT(timeevent.n == 16);

    /* 7. mobile.md (1 valid 0x08 diff record) */
    tbuf md = {0};
    put_objectid(&md, 2, 0x1111);
    bu32(&md, 0x00000008);
    bu32(&md, ARC_SAVE_MD_START);
    tbuf md_body = {0};
    put_obj_body_loc(&md_body, 5, 3);
    bput(&md, md_body.b, md_body.n);
    bu32(&md, ARC_SAVE_MD_END);

    /* 8. mobile.mdy (0xFFFFFFFF skip + 1 valid 0x77 mob record + 24-B V2 tail) */
    tbuf mdy = {0};
    bu32(&mdy, ARC_SAVE_MDY_SKIP);
    bu32(&mdy, 0x00000077);
    put_obj_body_loc(&mdy, 10, 20);
    for (int i = 0; i < 24; i++) bu8(&mdy, (uint8_t)(0xA0 + i));

    /* 9. fog.tmf (8 B) */
    tbuf tmf = {0};
    for (int i = 0; i < 8; i++) bu8(&tmf, (uint8_t)(0x50 + i));
    EXPECT(tmf.n == 8);

    /* Build .tfai index */
    tbuf tfai = {0};
    bentry_file(&tfai, "data.sav", (int32_t)datasav.n);
    bentry_file(&tfai, "data2.sav", (int32_t)data2sav.n);
    bentry_file(&tfai, "dlg.mes", (int32_t)dlgmes.n);
    bentry_dir(&tfai, "modules");
    bentry_dir(&tfai, "Arcanum");
    bentry_dir(&tfai, "maps");
    bentry_dir(&tfai, "TestTown");
    bentry_file(&tfai, "Anim.dat", (int32_t)anim.n);
    bentry_file(&tfai, "TimeEvent.dat", (int32_t)timeevent.n);
    bentry_file(&tfai, "mobile.md", (int32_t)md.n);
    bentry_file(&tfai, "mobile.mdy", (int32_t)mdy.n);
    bentry_file(&tfai, "fog.tmf", (int32_t)tmf.n);
    bentry_dirend(&tfai);
    bentry_dirend(&tfai);
    bentry_dirend(&tfai);
    bentry_dirend(&tfai);
    bentry_eof(&tfai);

    /* Build .tfaf blob in exact depth-first traversal order */
    tbuf tfaf = {0};
    bput(&tfaf, datasav.b, datasav.n);
    bput(&tfaf, data2sav.b, data2sav.n);
    bput(&tfaf, dlgmes.b, dlgmes.n);
    bput(&tfaf, anim.b, anim.n);
    bput(&tfaf, timeevent.b, timeevent.n);
    bput(&tfaf, md.b, md.n);
    bput(&tfaf, mdy.b, mdy.n);
    bput(&tfaf, tmf.b, tmf.n);

    /* Opaque 32-B GUID.dat */
    uint8_t guid_dat[32];
    for (int i = 0; i < 32; i++) guid_dat[i] = (uint8_t)(0xC0 ^ i);

    /* Load with arc_quest_store attached */
    arc_quest_store qs;
    EXPECT(arc_quest_init(&qs, NULL) == ARC_QUEST_OK);

    arc_savestate st;
    arc_savestate_init(&st);

    arc_savestate_load_req lreq = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b,
        .gsi_len = gsi.n,
        .tfai_buf = tfai.b,
        .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b,
        .tfaf_len = tfaf.n,
        .guid_dat_buf = guid_dat,
        .guid_dat_len = sizeof guid_dat,
        .force_single_player = 0,
        .quest_store = &qs,
        .wm_dst = NULL,
        .coop_gate = NULL,
    };

    EXPECT(arc_savestate_load(&st, &lreq) == ARC_SAVESTATE_OK);

    /* Advisory stats verification */
    const arc_savestate_stats *stats = arc_savestate_get_stats(&st);
    EXPECT(stats != NULL);
    EXPECT(stats->obj_ver_08 == 1);
    EXPECT(stats->obj_ver_77 == 1);
    EXPECT(stats->mdy_v2_tail_bytes == 24);
    EXPECT(stats->data_sav_rows == 2);

    arc_save_md_diff diff;
    size_t diff_count = 0;
    EXPECT(arc_savestate_extract_md_diffs(&st, NULL, &diff, 1, &diff_count, NULL)
        == ARC_SAVESTATE_OK);
    EXPECT(diff_count == 1);

    /* Save after read-only diff extraction. */
    arc_savestate_save_req sreq = {
        .origin = ARC_SAVESTATE_P1,
        .quest_store = &qs,
        .coop_override = NULL,
        .wm_src = NULL,
        .coop_gate = NULL,
    };
    arc_savestate_save_out sout = {0};
    EXPECT(arc_savestate_save(&st, &sreq, &sout) == ARC_SAVESTATE_OK);

    /* Assert 100% byte-for-byte identical round-trip */
    EXPECT(sout.gsi_len == gsi.n);
    EXPECT(memcmp(sout.gsi, gsi.b, sout.gsi_len) == 0);

    EXPECT(sout.tfai_len == tfai.n);
    EXPECT(memcmp(sout.tfai, tfai.b, sout.tfai_len) == 0);

    EXPECT(sout.tfaf_len == tfaf.n);
    EXPECT(memcmp(sout.tfaf, tfaf.b, sout.tfaf_len) == 0);

    EXPECT(sout.guid_dat_len == sizeof guid_dat);
    EXPECT(memcmp(sout.guid_dat, guid_dat, sout.guid_dat_len) == 0);

    arc_savestate_save_out_free(&sout);
    arc_savestate_free(&st);

    free(gsi.b); free(datasav.b); free(data2sav.b); free(dlgmes.b);
    free(anim.b); free(timeevent.b); free(md.b); free(md_body.b);
    free(mdy.b); free(tmf.b); free(tfai.b); free(tfaf.b);
}

/* ------------------------------------------------------------------------- *
 * ARC-12 (Audit #6): original-save restore plan — active-map spawn
 * extraction, robust non-clean mobile.md framing (bad object headers never
 * fatal), verbatim-raw advisories, and the map-name matcher.
 * ------------------------------------------------------------------------- */
static void test_arc12_original_restore_plan(void)
{
    /* mobile.md: two clean 0x08 diffs, then a bad-object-header record
     * (unknown version word — the non-clean case of fmt-save.md §16.1). */
    tbuf md = {0};
    put_objectid(&md, 2, 0x1111);
    bu32(&md, 0x00000008);
    bu32(&md, ARC_SAVE_MD_START);
    tbuf md_body1 = {0};
    put_obj_body_loc(&md_body1, 5, -3);
    bput(&md, md_body1.b, md_body1.n);
    bu32(&md, ARC_SAVE_MD_END);
    size_t first_diff_len = md.n;
    put_objectid(&md, 2, 0x2222);
    bu32(&md, 0x00000008);
    bu32(&md, ARC_SAVE_MD_START);
    tbuf md_body2 = {0};
    put_obj_body_loc(&md_body2, 7, 9);
    bput(&md, md_body2.b, md_body2.n);
    bu32(&md, ARC_SAVE_MD_END);
    put_objectid(&md, 2, 0x3333);
    bu32(&md, 0x0000BEEFu); /* unknown header version -> bad object header */
    bu32(&md, ARC_SAVE_MD_START);
    tbuf md_body3 = {0};
    put_obj_body_loc(&md_body3, 1, 1);
    bput(&md, md_body3.b, md_body3.n);
    bu32(&md, ARC_SAVE_MD_END);

    /* mobile.mdy (active map): skip dword + two contiguous 0x77 mobs with
     * inline locations, then a 12-B opaque V2 tail. */
    tbuf mdy_a = {0};
    bu32(&mdy_a, ARC_SAVE_MDY_SKIP);
    bu32(&mdy_a, 0x00000077);
    put_obj_body_loc(&mdy_a, 111, 222);
    bu32(&mdy_a, 0x00000077);
    put_obj_body_loc(&mdy_a, 333, 444);
    for (int i = 0; i < 12; i++) bu8(&mdy_a, (uint8_t)(0xA0 + i));

    /* mobile.mdy (OTHER map): one mob — counters only, never a spawn. */
    tbuf mdy_b = {0};
    bu32(&mdy_b, 0x00000077);
    put_obj_body_loc(&mdy_b, 9, 9);

    /* data.sav (2 rows) + raw TimeEvent.dat (no Anim.dat). */
    tbuf datasav = {0};
    bi32(&datasav, 0);
    bi32(&datasav, 2);
    for (int i = 0; i < 8; i++) bi32(&datasav, i);
    tbuf te = {0};
    for (int i = 0; i < 16; i++) bu8(&te, (uint8_t)i);

    tbuf gsi = {0};
    bi32(&gsi, 0);
    bpstr(&gsi, "Arcanum", 7);
    bpstr(&gsi, "Hero", 4);
    bi32(&gsi, 5);
    bi32(&gsi, 2);
    bi32(&gsi, 36000000);
    bi32(&gsi, 12);
    bi32(&gsi, 7);
    bi64(&gsi, ((int64_t)3 << 32) | 5);
    bi32(&gsi, 1);
    bpstr(&gsi, "Synth save", 10);

    tbuf tfai = {0};
    bentry_file(&tfai, "data.sav", (int32_t)datasav.n);
    bentry_dir(&tfai, "modules");
    bentry_dir(&tfai, "Arcanum");
    bentry_dir(&tfai, "maps");
    bentry_dir(&tfai, "SynthTownA");
    bentry_file(&tfai, "mobile.md", (int32_t)md.n);
    bentry_file(&tfai, "mobile.mdy", (int32_t)mdy_a.n);
    bentry_file(&tfai, "TimeEvent.dat", (int32_t)te.n);
    bentry_dirend(&tfai);
    bentry_dir(&tfai, "SynthTownB");
    bentry_file(&tfai, "MOBILE.MD", (int32_t)first_diff_len);
    bentry_file(&tfai, "mobile.mdy", (int32_t)mdy_b.n);
    bentry_dirend(&tfai);
    bentry_dirend(&tfai);
    bentry_dirend(&tfai);
    bentry_dirend(&tfai);
    bentry_eof(&tfai);

    tbuf tfaf = {0};
    bput(&tfaf, datasav.b, datasav.n);
    bput(&tfaf, md.b, md.n);
    bput(&tfaf, mdy_a.b, mdy_a.n);
    bput(&tfaf, te.b, te.n);
    bput(&tfaf, md.b, first_diff_len);
    bput(&tfaf, mdy_b.b, mdy_b.n);

    arc_quest_store qs;
    EXPECT(arc_quest_init(&qs, NULL) == ARC_QUEST_OK);
    arc_savestate st;
    arc_savestate_init(&st);
    arc_savestate_load_req lreq = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b,
        .gsi_len = gsi.n,
        .tfai_buf = tfai.b,
        .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b,
        .tfaf_len = tfaf.n,
        .force_single_player = 1,
        .quest_store = &qs,
    };
    /* Robustness: the non-clean mobile.md record must NOT fail the load. */
    EXPECT(arc_savestate_load(&st, &lreq) == ARC_SAVESTATE_OK);

    arc_save_md_diff diffs[3] = {0};
    size_t count = 0, skipped = 0;
    EXPECT(arc_savestate_extract_md_diffs(&st, "maps\\SYNTHTOWNA", diffs, 3,
                                        &count, &skipped) == ARC_SAVESTATE_OK);
    EXPECT(count == 2 && skipped == 1);
    EXPECT(diffs[0].object_id.oid_type == 2);
    EXPECT(memcmp(diffs[0].object_id.raw, md.b, sizeof diffs[0].object_id.raw) == 0);
    EXPECT(diffs[0].version == ARC_OBJ_VERSION_RETAIL && diffs[0].object_type == 0);
    EXPECT(!diffs[0].is_prototype && diffs[0].prop_collection_items == 3);
    EXPECT(diffs[0].prop_count == 1);
    EXPECT(diffs[0].has_location && diffs[0].tile_x == 5 && diffs[0].tile_y == -3);
    EXPECT(diffs[1].has_location && diffs[1].tile_x == 7 && diffs[1].tile_y == 9);

    EXPECT(arc_savestate_extract_md_diffs(&st, "SynthTownB", diffs, 3, &count, &skipped)
        == ARC_SAVESTATE_OK);
    EXPECT(count == 1 && skipped == 0);
    EXPECT(arc_savestate_extract_md_diffs(&st, "", diffs, 3, &count, &skipped)
        == ARC_SAVESTATE_OK);
    EXPECT(count == 3 && skipped == 1);
    EXPECT(arc_savestate_extract_md_diffs(&st, NULL, diffs, 1, &count, &skipped)
        == ARC_SAVESTATE_OK);
    EXPECT(count == 1 && skipped == 3 && diffs[0].tile_x == 5);
    EXPECT(arc_savestate_extract_md_diffs(&st, NULL, NULL, 0, &count, &skipped)
        == ARC_SAVESTATE_OK);
    EXPECT(count == 0 && skipped == 4);
    EXPECT(arc_savestate_extract_md_diffs(NULL, NULL, diffs, 3, &count, NULL)
        == ARC_SAVESTATE_EINVAL);
    EXPECT(arc_savestate_extract_md_diffs(&st, NULL, diffs, 3, NULL, NULL)
        == ARC_SAVESTATE_EINVAL);
    EXPECT(arc_savestate_extract_md_diffs(&st, NULL, NULL, 1, &count, NULL)
        == ARC_SAVESTATE_EINVAL);

    /* Active-map filtering ("maps\<map>" form, case-insensitive). */
    EXPECT(arc_savestate_path_is_active_map(
        "modules/Arcanum/maps/SynthTownA/mobile.mdy", "maps\\SYNTHTOWNA") == 1);
    EXPECT(arc_savestate_path_is_active_map(
        "modules/Arcanum/maps/SynthTownB/mobile.mdy", "maps\\SynthTownA") == 0);
    EXPECT(arc_savestate_path_is_active_map(NULL, "maps\\SynthTownA") == 0);
    EXPECT(arc_savestate_path_is_active_map(
        "modules/Arcanum/maps/SynthTownA/mobile.mdy", NULL) == 0);

    arc_savestate_restore_plan plan;
    EXPECT(arc_savestate_build_restore_plan(&st, "maps\\SynthTownA", &plan)
        == ARC_SAVESTATE_OK);
    EXPECT(plan.spawn_count == 2);
    EXPECT(plan.spawns[0].has_location == 1);
    EXPECT(plan.spawns[0].tile_x == 111);
    EXPECT(plan.spawns[0].tile_y == 222);
    EXPECT(plan.spawns[1].has_location == 1);
    EXPECT(plan.spawns[1].tile_x == 333);
    EXPECT(plan.spawns[1].tile_y == 444);
    EXPECT(plan.spawns[0].object_type == plan.spawns[1].object_type);
    EXPECT(plan.mdy_mob_total == 3);       /* both maps' clean mob records */
    EXPECT(plan.mdy_tail_bytes == 12);     /* opaque V2 tail (SV-MDY)       */
    EXPECT(plan.md_records == 4);          /* 3 clean + 1 framed-bad record */
    EXPECT(plan.md_bad == 1);              /* the bad-object-header case    */
    EXPECT(plan.has_timeevent == 1);
    EXPECT(plan.timeevent_bytes == te.n);
    EXPECT(plan.has_anim == 0);
    EXPECT(plan.anim_bytes == 0);
    EXPECT(plan.mdy_tail_unknown == 1 && plan.mdy_tail_residue == 0);
    EXPECT(plan.datasav_rows == 2);

    /* Other active map: only its own instances become spawns. */
    arc_savestate_restore_plan plan_b;
    EXPECT(arc_savestate_build_restore_plan(&st, "SynthTownB", &plan_b)
        == ARC_SAVESTATE_OK);
    EXPECT(plan_b.spawn_count == 1);
    EXPECT(plan_b.spawns[0].tile_x == 9);
    EXPECT(plan_b.spawns[0].tile_y == 9);
    EXPECT(plan_b.md_bad == 1);

        /* A sub-12-byte opaque remainder is residue, not a V2 boundary. */
        tbuf residue = {0};
        bu32(&residue, 0x00000077);
        put_obj_body_loc(&residue, 6, 6);
        bu8(&residue, 0xA5); bu8(&residue, 0x5A);
        arc_savestate residue_st;
        arc_savestate_init(&residue_st);
        tbuf residue_tfai = {0}, residue_tfaf = {0};
        bentry_dir(&residue_tfai, "modules"); bentry_dir(&residue_tfai, "Arcanum");
        bentry_dir(&residue_tfai, "maps"); bentry_dir(&residue_tfai, "Test");
        bentry_file(&residue_tfai, "mobile.mdy", (int32_t)residue.n);
        bentry_dirend(&residue_tfai); bentry_dirend(&residue_tfai);
        bentry_dirend(&residue_tfai); bentry_dirend(&residue_tfai);
        bentry_eof(&residue_tfai);
        bput(&residue_tfaf, residue.b, residue.n);
        tbuf residue_gsi = {0};
        put_min_gsi(&residue_gsi);
        arc_savestate_load_req residue_req = { .origin = ARC_SAVESTATE_P1,
            .gsi_buf = residue_gsi.b, .gsi_len = residue_gsi.n,
            .tfai_buf = residue_tfai.b, .tfai_len = residue_tfai.n,
            .tfaf_buf = residue_tfaf.b, .tfaf_len = residue_tfaf.n,
            .force_single_player = 1 };
        EXPECT(arc_savestate_load(&residue_st, &residue_req) == ARC_SAVESTATE_OK);
        arc_savestate_restore_plan residue_plan;
        EXPECT(arc_savestate_build_restore_plan(&residue_st, NULL, &residue_plan)
            == ARC_SAVESTATE_OK);
        EXPECT(residue_plan.mdy_tail_bytes == 2);
        EXPECT(residue_plan.mdy_tail_unknown == 0 && residue_plan.mdy_tail_residue == 1);
        arc_savestate_free(&residue_st);
        free(residue.b); free(residue_tfai.b); free(residue_tfaf.b); free(residue_gsi.b);

    /* No active map: counters only, never spawns. */
    arc_savestate_restore_plan plan_c;
    EXPECT(arc_savestate_build_restore_plan(&st, NULL, &plan_c)
        == ARC_SAVESTATE_OK);
    EXPECT(plan_c.spawn_count == 0);
    EXPECT(plan_c.mdy_mob_total == 3);

    EXPECT(plan_c.has_timeevent == 1 && plan_c.timeevent_bytes == te.n);
    EXPECT(plan_c.has_anim == 0 && plan_c.anim_bytes == 0);

    EXPECT(arc_savestate_build_restore_plan(NULL, NULL, &plan_c)
        == ARC_SAVESTATE_EINVAL);

    /* ARC-23/ARC-33: active-map detection — only SynthTownA's mobile.mdy
     * carries a V2-CONSISTENT tail (clean boundary, >= 12 B, no mob header),
     * so the assumption pick is SynthTownA; the matcher must agree on the
     * detected dir. ARC-33 fail-closed pin: even this V2-consistent tail is
     * NOT proof — *confirmed must stay 0 (magic unknown, B-070), so no
     * consumer may adopt coordinates off this pick. */
    char det[128];
    int amb = -1;
    int conf = -1;
    EXPECT(arc_savestate_detect_active_map(&st, det, sizeof det, &amb, &conf)
        == ARC_SAVESTATE_OK);
    EXPECT(amb == 0);
    EXPECT(conf == 0);
    EXPECT(det[0] != '\0');
    EXPECT(arc_savestate_path_is_active_map(
        "modules/Arcanum/maps/SynthTownA/mobile.mdy", det) == 1);
    EXPECT(arc_savestate_path_is_active_map(
        "modules/Arcanum/maps/SynthTownB/mobile.mdy", det) == 0);
    EXPECT(arc_savestate_detect_active_map(NULL, det, sizeof det, &amb, &conf)
        == ARC_SAVESTATE_EINVAL);

    /* Ambiguity: a second party tail on another map -> no map, amb=1. */
    {
        tbuf mdy_b2 = {0};
        bu32(&mdy_b2, 0x00000077);
        put_obj_body_loc(&mdy_b2, 4, 4);
        for (int i = 0; i < 12; i++) bu8(&mdy_b2, (uint8_t)(0xC0 + i));
        tbuf tfai2 = {0};
        bentry_file(&tfai2, "data.sav", (int32_t)datasav.n);
        bentry_dir(&tfai2, "modules");
        bentry_dir(&tfai2, "Arcanum");
        bentry_dir(&tfai2, "maps");
        bentry_dir(&tfai2, "SynthTownA");
        bentry_file(&tfai2, "mobile.mdy", (int32_t)mdy_a.n);
        bentry_dirend(&tfai2);
        bentry_dir(&tfai2, "SynthTownB");
        bentry_file(&tfai2, "mobile.mdy", (int32_t)mdy_b2.n);
        bentry_dirend(&tfai2);
        bentry_dirend(&tfai2);
        bentry_dirend(&tfai2);
        bentry_dirend(&tfai2);
        bentry_eof(&tfai2);
        tbuf tfaf2 = {0};
        bput(&tfaf2, datasav.b, datasav.n);
        bput(&tfaf2, mdy_a.b, mdy_a.n);
        bput(&tfaf2, mdy_b2.b, mdy_b2.n);
        arc_savestate st2;
        arc_savestate_init(&st2);
        arc_savestate_load_req lreq2 = lreq;
        lreq2.tfai_buf = tfai2.b;
        lreq2.tfai_len = tfai2.n;
        lreq2.tfaf_buf = tfaf2.b;
        lreq2.tfaf_len = tfaf2.n;
        EXPECT(arc_savestate_load(&st2, &lreq2) == ARC_SAVESTATE_OK);
        char det2[128];
        int amb2 = 0;
        int conf2 = -1;
        EXPECT(arc_savestate_detect_active_map(&st2, det2, sizeof det2,
                                               &amb2, &conf2)
            == ARC_SAVESTATE_OK);
        EXPECT(amb2 == 1);
        EXPECT(conf2 == 0);   /* ambiguous V2-consistent tails: never proof */
        EXPECT(det2[0] == '\0');
        arc_savestate_free(&st2);
        free(tfai2.b); free(tfaf2.b); free(mdy_b2.b);
    }

    /* ARC-33: a RESIDUE tail (record header matched, body truncated) is
     * proven parser damage — it must NOT act as a party signal. Two
     * committed maps, one clean (no tail) and one truncated-body mdy: no
     * V2-consistent candidate exists, so detection returns NOTHING (the
     * pre-ARC-33 gate would have "confirmed" the truncated map off the
     * mere tail length). */
    {
        tbuf mdy_res = {0};
        bu32(&mdy_res, 0x00000077);
        put_obj_body_loc(&mdy_res, 6, 6);
        mdy_res.n = 56; /* cut inside the body: header ok, body truncated */
        tbuf tfai4 = {0};
        bentry_file(&tfai4, "data.sav", (int32_t)datasav.n);
        bentry_dir(&tfai4, "modules");
        bentry_dir(&tfai4, "Arcanum");
        bentry_dir(&tfai4, "maps");
        bentry_dir(&tfai4, "SynthTownA");
        bentry_file(&tfai4, "mobile.mdy", (int32_t)mdy_b.n);
        bentry_dirend(&tfai4);
        bentry_dir(&tfai4, "SynthTownC");
        bentry_file(&tfai4, "mobile.mdy", (int32_t)mdy_res.n);
        bentry_dirend(&tfai4);
        bentry_dirend(&tfai4);
        bentry_dirend(&tfai4);
        bentry_dirend(&tfai4);
        bentry_eof(&tfai4);
        tbuf tfaf4 = {0};
        bput(&tfaf4, datasav.b, datasav.n);
        bput(&tfaf4, mdy_b.b, mdy_b.n);
        bput(&tfaf4, mdy_res.b, mdy_res.n);
        arc_savestate st4;
        arc_savestate_init(&st4);
        arc_savestate_load_req lreq4 = lreq;
        lreq4.tfai_buf = tfai4.b;
        lreq4.tfai_len = tfai4.n;
        lreq4.tfaf_buf = tfaf4.b;
        lreq4.tfaf_len = tfaf4.n;
        EXPECT(arc_savestate_load(&st4, &lreq4) == ARC_SAVESTATE_OK);
        char det4[128];
        int amb4 = -1;
        int conf4 = -1;
        EXPECT(arc_savestate_detect_active_map(&st4, det4, sizeof det4,
                                               &amb4, &conf4)
            == ARC_SAVESTATE_OK);
        EXPECT(amb4 == 0);
        EXPECT(conf4 == 0);
        EXPECT(det4[0] == '\0'); /* residue is not a party signal: no pick */
        arc_savestate_free(&st4);
        free(tfai4.b); free(tfaf4.b); free(mdy_res.b);
    }

    /* ARC-33: a sole committed map whose mdy is truncated residue still
     * gets the documented sole-map assumption pick — but NEVER a
     * confirmation (the load host must keep the scene start). */
    {
        tbuf mdy_res2 = {0};
        bu32(&mdy_res2, 0x00000077);
        put_obj_body_loc(&mdy_res2, 6, 6);
        mdy_res2.n = 56;
        tbuf tfai5 = {0};
        bentry_file(&tfai5, "data.sav", (int32_t)datasav.n);
        bentry_dir(&tfai5, "modules");
        bentry_dir(&tfai5, "Arcanum");
        bentry_dir(&tfai5, "maps");
        bentry_dir(&tfai5, "SynthTownC");
        bentry_file(&tfai5, "mobile.mdy", (int32_t)mdy_res2.n);
        bentry_dirend(&tfai5);
        bentry_dirend(&tfai5);
        bentry_dirend(&tfai5);
        bentry_dirend(&tfai5);
        bentry_eof(&tfai5);
        tbuf tfaf5 = {0};
        bput(&tfaf5, datasav.b, datasav.n);
        bput(&tfaf5, mdy_res2.b, mdy_res2.n);
        arc_savestate st5;
        arc_savestate_init(&st5);
        arc_savestate_load_req lreq5 = lreq;
        lreq5.tfai_buf = tfai5.b;
        lreq5.tfai_len = tfai5.n;
        lreq5.tfaf_buf = tfaf5.b;
        lreq5.tfaf_len = tfaf5.n;
        EXPECT(arc_savestate_load(&st5, &lreq5) == ARC_SAVESTATE_OK);
        char det5[128];
        int amb5 = -1;
        int conf5 = -1;
        EXPECT(arc_savestate_detect_active_map(&st5, det5, sizeof det5,
                                               &amb5, &conf5)
            == ARC_SAVESTATE_OK);
        EXPECT(amb5 == 0);
        EXPECT(conf5 == 0); /* assumption pick only — never confirmation */
        EXPECT(arc_savestate_path_is_active_map(
            "modules/Arcanum/maps/SynthTownC/mobile.mdy", det5) == 1);
        arc_savestate_free(&st5);
        free(tfai5.b); free(tfaf5.b); free(mdy_res2.b);
    }

    /* Single committed map without any tail: that one map is the
     * documented fallback detection. */
    {
        tbuf tfai3 = {0};
        bentry_file(&tfai3, "data.sav", (int32_t)datasav.n);
        bentry_dir(&tfai3, "modules");
        bentry_dir(&tfai3, "Arcanum");
        bentry_dir(&tfai3, "maps");
        bentry_dir(&tfai3, "SynthTownB");
        bentry_file(&tfai3, "mobile.mdy", (int32_t)mdy_b.n);
        bentry_dirend(&tfai3);
        bentry_dirend(&tfai3);
        bentry_dirend(&tfai3);
        bentry_dirend(&tfai3);
        bentry_eof(&tfai3);
        tbuf tfaf3 = {0};
        bput(&tfaf3, datasav.b, datasav.n);
        bput(&tfaf3, mdy_b.b, mdy_b.n);
        arc_savestate st3;
        arc_savestate_init(&st3);
        arc_savestate_load_req lreq3 = lreq;
        lreq3.tfai_buf = tfai3.b;
        lreq3.tfai_len = tfai3.n;
        lreq3.tfaf_buf = tfaf3.b;
        lreq3.tfaf_len = tfaf3.n;
        EXPECT(arc_savestate_load(&st3, &lreq3) == ARC_SAVESTATE_OK);
        char det3[128];
        int amb3 = -1;
        int conf3 = -1;
        EXPECT(arc_savestate_detect_active_map(&st3, det3, sizeof det3,
                                               &amb3, &conf3)
            == ARC_SAVESTATE_OK);
        EXPECT(amb3 == 0);
        EXPECT(conf3 == 0); /* sole-map fallback: assumption, never proof  */
        EXPECT(arc_savestate_path_is_active_map(
            "modules/Arcanum/maps/SynthTownB/mobile.mdy", det3) == 1);
        arc_savestate_free(&st3);
        free(tfai3.b); free(tfaf3.b);
    }

    arc_savestate_free(&st);
    free(gsi.b); free(datasav.b); free(te.b); free(md.b);
    free(md_body1.b); free(md_body2.b); free(md_body3.b);
    free(mdy_a.b); free(mdy_b.b); free(tfai.b); free(tfaf.b);
}

static uint32_t test_rng_draw(void *ud, uint32_t bound)
{
    (void)ud;
    return bound > 1 ? 50 : 0;
}

/* ------------------------------------------------------------------------- *
 * Test 2: Mutated quest, worldmap, co-op roundtrip
 * ------------------------------------------------------------------------- */
static void test_mutated_quest_worldmap_coop_roundtrip(void)
{
    /* Minimal slot with data.sav, data2.sav, Anim.dat, TimeEvent.dat, mobile.mdy */
    tbuf gsi = {0};
    bi32(&gsi, 0);
    bpstr(&gsi, "Arcanum", 7);
    bpstr(&gsi, "Hero", 4);
    bi32(&gsi, 1);
    bi32(&gsi, 0);
    bi32(&gsi, 1000);
    bi32(&gsi, 1);
    bi32(&gsi, 1);
    bi64(&gsi, 0);
    bi32(&gsi, 0);
    bpstr(&gsi, "Save1", 5);

    tbuf datasav = {0};
    bi32(&datasav, 0); bi32(&datasav, 1);
    for (int i = 0; i < 4; i++) bi32(&datasav, 0x1234);

    tbuf data2sav = {0};
    for (int i = 0; i < 32; i++) {
        bi32(&data2sav, 0);
        bi32(&data2sav, 50000 + i);
    }

    tbuf anim = {0};
    for (int i = 0; i < 12; i++) bu8(&anim, (uint8_t)(i + 1));

    tbuf timeevent = {0};
    for (int i = 0; i < 16; i++) bu8(&timeevent, (uint8_t)(i + 0x20));

    tbuf mdy = {0};
    bu32(&mdy, 0x00000077);
    put_obj_body_loc(&mdy, 10, 20);
    uint8_t v2_tail[24];
    for (int i = 0; i < 24; i++) v2_tail[i] = (uint8_t)(0x70 + i);
    bput(&mdy, v2_tail, sizeof v2_tail);

    tbuf tfai = {0};
    bentry_file(&tfai, "data.sav", (int32_t)datasav.n);
    bentry_file(&tfai, "data2.sav", (int32_t)data2sav.n);
    bentry_dir(&tfai, "maps");
    bentry_dir(&tfai, "Town");
    bentry_file(&tfai, "Anim.dat", (int32_t)anim.n);
    bentry_file(&tfai, "TimeEvent.dat", (int32_t)timeevent.n);
    bentry_file(&tfai, "mobile.mdy", (int32_t)mdy.n);
    bentry_dirend(&tfai);
    bentry_dirend(&tfai);
    bentry_eof(&tfai);

    tbuf tfaf = {0};
    bput(&tfaf, datasav.b, datasav.n);
    bput(&tfaf, data2sav.b, data2sav.n);
    bput(&tfaf, anim.b, anim.n);
    bput(&tfaf, timeevent.b, timeevent.n);
    bput(&tfaf, mdy.b, mdy.n);

    arc_quest_store qs;
    EXPECT(arc_quest_init(&qs, NULL) == ARC_QUEST_OK);

    arc_savestate st;
    arc_savestate_init(&st);
    arc_savestate_load_req lreq = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b,
        .gsi_len = gsi.n,
        .tfai_buf = tfai.b,
        .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b,
        .tfaf_len = tfaf.n,
        .quest_store = &qs,
    };
    EXPECT(arc_savestate_load(&st, &lreq) == ARC_SAVESTATE_OK);

    /* 1. Mutate quest store */
    EXPECT(arc_quest_exec_action(&qs, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, 50005, 2, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&qs, ARC_QUEST_SAT_SET_STORY_STATE, 42, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);

    /* 2. Setup worldmap save source */
    arc_wm_area areas[2] = {
        { .id = 100, .wx = 10, .wy = 10, .maps = NULL, .nmaps = 0 },
        { .id = 200, .wx = 50, .wy = 50, .maps = NULL, .nmaps = 0 },
    };
    uint8_t known_bits[1] = { 0 };
    arc_wm_graph wm_graph;
    EXPECT(arc_wm_graph_init(&wm_graph, areas, 2, known_bits) == ARC_WM_OK);
    EXPECT(arc_wm_mark_known(&wm_graph, 100) == ARC_WM_OK);

    static const int32_t seg5[1] = { 10 };
    arc_wm_journey journey;
    arc_wm_journey_cfg jcfg;
    memset(&jcfg, 0, sizeof jcfg);
    jcfg.segments = seg5;
    jcfg.nseg = 1;
    jcfg.rate_num = 1;
    jcfg.rate_den = 1;
    jcfg.trigger_bound = 100;
    jcfg.rng.draw = test_rng_draw;

    EXPECT(arc_wm_journey_start(&journey, &jcfg) == ARC_WM_OK);
    arc_wm_advance_result ar;
    EXPECT(arc_wm_travel_advance(&journey, 3, &ar) == ARC_WM_OK);
    EXPECT(journey.pos == 3 && journey.minutes == 3);

    arc_wm_save_src wm_src = {
        .graph = &wm_graph,
        .journey = &journey,
        .enc = NULL,
        .vanilla_raw = NULL,
        .vanilla_len = 0,
    };

    /* 3. Co-op override */
    arc_coop_sav cov = {
        .magic = ARC_COOP_SAV_MAGIC,
        .version = ARC_COOP_SAV_VERSION,
        .coop_enabled = 1,
        .p2_slot_index = 2,
    };

    /* 4. Update GSI fields */
    st.gsi.game_time_ms = 42000000;
    st.gsi.leader_loc = ((int64_t)88 << 32) | 99;

    /* 5. Save */
    arc_savestate_save_req sreq = {
        .origin = ARC_SAVESTATE_P1,
        .quest_store = &qs,
        .coop_override = &cov,
        .wm_src = &wm_src,
    };
    arc_savestate_save_out sout = {0};
    EXPECT(arc_savestate_save(&st, &sreq, &sout) == ARC_SAVESTATE_OK);

    /* 6. Load into fresh structures */
    arc_savestate fresh_st;
    arc_savestate_init(&fresh_st);

    arc_quest_store fresh_qs;
    EXPECT(arc_quest_init(&fresh_qs, NULL) == ARC_QUEST_OK);

    arc_wm_area fresh_areas[2] = {
        { .id = 100, .wx = 10, .wy = 10, .maps = NULL, .nmaps = 0 },
        { .id = 200, .wx = 50, .wy = 50, .maps = NULL, .nmaps = 0 },
    };
    uint8_t fresh_known[1] = { 0 };
    arc_wm_graph fresh_graph;
    EXPECT(arc_wm_graph_init(&fresh_graph, fresh_areas, 2, fresh_known) == ARC_WM_OK);

    arc_wm_journey fresh_journey;
    memset(&fresh_journey, 0, sizeof fresh_journey);
    int has_journey = 0;
    int32_t seg_buf[4];
    int64_t ck_buf[4], ev_buf[4];
    arc_wm_save_dst wm_dst = {
        .graph = &fresh_graph,
        .journey = &fresh_journey,
        .has_journey_out = &has_journey,
        .segments = seg_buf, .seg_cap = 4,
        .checks = ck_buf, .check_cap = 4,
        .events = ev_buf, .event_cap = 4,
        .rng_hook = { .draw = test_rng_draw },
    };

    arc_savestate_load_req fresh_lreq = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = sout.gsi,
        .gsi_len = sout.gsi_len,
        .tfai_buf = sout.tfai,
        .tfai_len = sout.tfai_len,
        .tfaf_buf = sout.tfaf,
        .tfaf_len = sout.tfaf_len,
        .quest_store = &fresh_qs,
        .wm_dst = &wm_dst,
    };
    EXPECT(arc_savestate_load(&fresh_st, &fresh_lreq) == ARC_SAVESTATE_OK);

    /* Verify mutated values restored */
    EXPECT(fresh_st.gsi.game_time_ms == 42000000);
    EXPECT(fresh_st.gsi.leader_loc == (((int64_t)88 << 32) | 99));
    EXPECT(fresh_st.gsi.story_state == 42);
    EXPECT(fresh_st.coop.coop_enabled == 1);
    EXPECT(fresh_st.coop.p2_slot_index == 2);
    EXPECT(fresh_st.has_coop_sav == 1);

    EXPECT(arc_quest_global_state(&fresh_qs, 50005) == 2);
    EXPECT(arc_quest_story_state(&fresh_qs) == 42);

    EXPECT(arc_wm_is_known(&fresh_graph, 100) == 1);
    EXPECT(arc_wm_is_known(&fresh_graph, 200) == 0);
    EXPECT(has_journey == 1);
    EXPECT(fresh_journey.pos == 3 && fresh_journey.minutes == 3);

    /* Verify Anim.dat, TimeEvent.dat, data.sav, and mobile.mdy V2 tail are STILL byte-for-byte identical */
    const uint8_t *p_anim = NULL; size_t len_anim = 0;
    EXPECT(arc_savestate_find_payload(&fresh_st, "Anim.dat", &p_anim, &len_anim) == ARC_SAVESTATE_OK);
    EXPECT(len_anim == anim.n && memcmp(p_anim, anim.b, len_anim) == 0);

    const uint8_t *p_time = NULL; size_t len_time = 0;
    EXPECT(arc_savestate_find_payload(&fresh_st, "TimeEvent.dat", &p_time, &len_time) == ARC_SAVESTATE_OK);
    EXPECT(len_time == timeevent.n && memcmp(p_time, timeevent.b, len_time) == 0);

    const uint8_t *p_datasav = NULL; size_t len_datasav = 0;
    EXPECT(arc_savestate_find_payload(&fresh_st, "data.sav", &p_datasav, &len_datasav) == ARC_SAVESTATE_OK);
    EXPECT(len_datasav == datasav.n && memcmp(p_datasav, datasav.b, len_datasav) == 0);

    const uint8_t *p_mdy = NULL; size_t len_mdy = 0;
    EXPECT(arc_savestate_find_payload(&fresh_st, "mobile.mdy", &p_mdy, &len_mdy) == ARC_SAVESTATE_OK);
    /* In mobile.mdy, the last 24 bytes are the V2 tail */
    EXPECT(len_mdy >= 24);
    EXPECT(memcmp(p_mdy + len_mdy - 24, v2_tail, 24) == 0);

    arc_savestate_save_out_free(&sout);
    arc_savestate_free(&st);
    arc_savestate_free(&fresh_st);

    free(gsi.b); free(datasav.b); free(data2sav.b); free(anim.b);
    free(timeevent.b); free(mdy.b); free(tfai.b); free(tfaf.b);
}

/* ------------------------------------------------------------------------- *
 * Test 3: T-COOP-1 co-op & single player compatibility
 * ------------------------------------------------------------------------- */
static void test_coop_single_player_compat(void)
{
    /* 1. Vanilla slot without coop.sav */
    tbuf gsi = {0};
    bi32(&gsi, 0); bpstr(&gsi, "Arcanum", 7); bpstr(&gsi, "Hero", 4);
    bi32(&gsi, 1); bi32(&gsi, 0); bi32(&gsi, 1000); bi32(&gsi, 1); bi32(&gsi, 1);
    bi64(&gsi, 0); bi32(&gsi, 0); bpstr(&gsi, "Vanilla", 7);

    tbuf tfai_vanilla = {0};
    bentry_file(&tfai_vanilla, "data.sav", 8);
    bentry_eof(&tfai_vanilla);

    tbuf tfaf_vanilla = {0};
    bi32(&tfaf_vanilla, 0); bi32(&tfaf_vanilla, 0);

    arc_savestate st_vanilla;
    arc_savestate_init(&st_vanilla);
    arc_savestate_load_req req_v = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai_vanilla.b, .tfai_len = tfai_vanilla.n,
        .tfaf_buf = tfaf_vanilla.b, .tfaf_len = tfaf_vanilla.n,
    };
    EXPECT(arc_savestate_load(&st_vanilla, &req_v) == ARC_SAVESTATE_OK);
    EXPECT(st_vanilla.has_coop_sav == 0);
    EXPECT(st_vanilla.coop.coop_enabled == 0);
    EXPECT(st_vanilla.active_coop_enabled == 0);

    /* 2. Co-op slot with coop.sav */
    tbuf coop_payload = {0};
    bu32(&coop_payload, ARC_COOP_SAV_MAGIC);
    bu32(&coop_payload, ARC_COOP_SAV_VERSION);
    bu8(&coop_payload, 1); /* coop_enabled = 1 */
    bu8(&coop_payload, 2); /* p2_slot = 2 */
    bu8(&coop_payload, 0); bu8(&coop_payload, 0);

    tbuf tfai_coop = {0};
    bentry_file(&tfai_coop, "data.sav", 8);
    bentry_file(&tfai_coop, "coop.sav", 12);
    bentry_eof(&tfai_coop);

    tbuf tfaf_coop = {0};
    bi32(&tfaf_coop, 0); bi32(&tfaf_coop, 0);
    bput(&tfaf_coop, coop_payload.b, coop_payload.n);

    arc_savestate st_coop;
    arc_savestate_init(&st_coop);
    arc_savestate_load_req req_c = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai_coop.b, .tfai_len = tfai_coop.n,
        .tfaf_buf = tfaf_coop.b, .tfaf_len = tfaf_coop.n,
        .force_single_player = 1, /* force SP! */
    };
    EXPECT(arc_savestate_load(&st_coop, &req_c) == ARC_SAVESTATE_OK);
    EXPECT(st_coop.has_coop_sav == 1);
    EXPECT(st_coop.coop.coop_enabled == 1);
    EXPECT(st_coop.active_coop_enabled == 0); /* P1 controls all! */

    /* Save untouched without coop_override -> preserves coop.sav payload */
    arc_savestate_save_req sreq = {
        .origin = ARC_SAVESTATE_P1,
    };
    arc_savestate_save_out sout = {0};
    EXPECT(arc_savestate_save(&st_coop, &sreq, &sout) == ARC_SAVESTATE_OK);

    const uint8_t *p_coop = NULL; size_t len_coop = 0;
    EXPECT(arc_savestate_find_payload(&st_coop, "coop.sav", &p_coop, &len_coop) == ARC_SAVESTATE_OK);
    EXPECT(len_coop == 12);
    EXPECT(memcmp(p_coop, coop_payload.b, 12) == 0);

    arc_savestate_save_out_free(&sout);
    arc_savestate_free(&st_vanilla);
    arc_savestate_free(&st_coop);
    free(gsi.b); free(tfai_vanilla.b); free(tfaf_vanilla.b);
    free(coop_payload.b); free(tfai_coop.b); free(tfaf_coop.b);
}

/* ------------------------------------------------------------------------- *
 * Test 4: Corrupt & truncated inputs
 * ------------------------------------------------------------------------- */
static void test_corrupt_and_truncated_inputs(void)
{
    tbuf gsi = {0};
    bi32(&gsi, 0); bpstr(&gsi, "Arcanum", 7); bpstr(&gsi, "Hero", 4);
    bi32(&gsi, 1); bi32(&gsi, 0); bi32(&gsi, 1000); bi32(&gsi, 1); bi32(&gsi, 1);
    bi64(&gsi, 0); bi32(&gsi, 0); bpstr(&gsi, "Test", 4);

    tbuf tfai = {0};
    bentry_file(&tfai, "data.sav", 8);
    bentry_eof(&tfai);

    tbuf tfaf = {0};
    bi32(&tfaf, 0); bi32(&tfaf, 0);

    arc_savestate st;
    arc_savestate_init(&st);

    /* 1. Mismatched tfaf length: tfaf_len - 1 */
    arc_savestate_load_req req1 = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai.b, .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b, .tfaf_len = tfaf.n - 1,
    };
    EXPECT(arc_savestate_load(&st, &req1) == ARC_SAVESTATE_ETRUNC);
    EXPECT(st.entry_count == 0);

    /* 2. Mismatched tfaf length: tfaf_len + 1 */
    uint8_t tfaf_plus[9] = {0};
    arc_savestate_load_req req2 = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai.b, .tfai_len = tfai.n,
        .tfaf_buf = tfaf_plus, .tfaf_len = sizeof tfaf_plus,
    };
    EXPECT(arc_savestate_load(&st, &req2) == ARC_SAVESTATE_ETRUNC);
    EXPECT(st.entry_count == 0);

    /* 3. Truncated GSI */
    arc_savestate_load_req req3 = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n - 2,
        .tfai_buf = tfai.b, .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b, .tfaf_len = tfaf.n,
    };
    EXPECT(arc_savestate_load(&st, &req3) == ARC_SAVESTATE_ETRUNC);
    EXPECT(st.entry_count == 0);

    /* 4. Unclosed directory in TFAI */
    tbuf tfai_unclosed = {0};
    bentry_dir(&tfai_unclosed, "UnclosedDir");
    bentry_file(&tfai_unclosed, "foo.dat", 0);
    /* missing dirend and eof */
    arc_savestate_load_req req4 = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai_unclosed.b, .tfai_len = tfai_unclosed.n,
        .tfaf_buf = tfaf.b, .tfaf_len = 0,
    };
    EXPECT(arc_savestate_load(&st, &req4) == ARC_SAVESTATE_ETRUNC);
    EXPECT(st.entry_count == 0);

    arc_savestate_free(&st);
    free(gsi.b); free(tfai.b); free(tfaf.b); free(tfai_unclosed.b);
}

/* ------------------------------------------------------------------------- *
 * Test 5: SA-19 P2 save/load denied
 * ------------------------------------------------------------------------- */
static void test_sa19_p2_save_load_denied(void)
{
    tbuf gsi = {0};
    bi32(&gsi, 0); bpstr(&gsi, "Arcanum", 7); bpstr(&gsi, "Hero", 4);
    bi32(&gsi, 1); bi32(&gsi, 0); bi32(&gsi, 1000); bi32(&gsi, 1); bi32(&gsi, 1);
    bi64(&gsi, 0); bi32(&gsi, 0); bpstr(&gsi, "Test", 4);

    tbuf tfai = {0};
    bentry_file(&tfai, "data.sav", 8);
    bentry_eof(&tfai);

    tbuf tfaf = {0};
    bi32(&tfaf, 0); bi32(&tfaf, 0);

    arc_coop_owned gate;
    arc_coop_owned_init(&gate, 1);

    arc_savestate st;
    arc_savestate_init(&st);

    /* 1. P2 load denied */
    arc_savestate_load_req lreq_p2 = {
        .origin = ARC_SAVESTATE_P2,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai.b, .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b, .tfaf_len = tfaf.n,
        .coop_gate = &gate,
    };
    EXPECT(arc_savestate_load(&st, &lreq_p2) == ARC_SAVESTATE_EDENIED);
    EXPECT(st.stats.p2_denied == 1);
    EXPECT(gate.denied[ARC_COOP_CAT_SAVELOAD] == 1);
    EXPECT(st.entry_count == 0); /* Zero state mutated! */

    /* 2. P1 load succeeds */
    arc_savestate_load_req lreq_p1 = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai.b, .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b, .tfaf_len = tfaf.n,
        .coop_gate = &gate,
    };
    EXPECT(arc_savestate_load(&st, &lreq_p1) == ARC_SAVESTATE_OK);
    EXPECT(st.stats.p2_denied == 1);
    EXPECT(st.entry_count > 0);

    /* 3. P2 save denied */
    arc_savestate_save_req sreq_p2 = {
        .origin = ARC_SAVESTATE_P2,
        .coop_gate = &gate,
    };
    arc_savestate_save_out sout = {0};
    EXPECT(arc_savestate_save(&st, &sreq_p2, &sout) == ARC_SAVESTATE_EDENIED);
    EXPECT(st.stats.p2_denied == 2);
    EXPECT(gate.denied[ARC_COOP_CAT_SAVELOAD] == 2);
    EXPECT(sout.gsi == NULL && sout.tfai == NULL && sout.tfaf == NULL);

    /* 4. AUTOSAVE save succeeds */
    arc_savestate_save_req sreq_auto = {
        .origin = ARC_SAVESTATE_AUTOSAVE,
        .coop_gate = &gate,
    };
    EXPECT(arc_savestate_save(&st, &sreq_auto, &sout) == ARC_SAVESTATE_OK);
    EXPECT(sout.gsi != NULL && sout.tfai != NULL && sout.tfaf != NULL);

    arc_savestate_save_out_free(&sout);
    arc_savestate_free(&st);
    free(gsi.b); free(tfai.b); free(tfaf.b);
}

/* ------------------------------------------------------------------------- *
 * Test 6: Peek GSI & Determinism
 * ------------------------------------------------------------------------- */
static void test_peek_gsi_and_determinism(void)
{
    tbuf gsi = {0};
    bi32(&gsi, 0); bpstr(&gsi, "Arcanum", 7); bpstr(&gsi, "Arronax", 7);
    bi32(&gsi, 42); bi32(&gsi, 10); bi32(&gsi, 200000); bi32(&gsi, 5); bi32(&gsi, 15);
    bi64(&gsi, ((int64_t)12 << 32) | 34); bi32(&gsi, 9); bpstr(&gsi, "PeekTest", 8);

    arc_gsi peek;
    EXPECT(arc_savestate_peek_gsi(gsi.b, gsi.n, &peek) == ARC_SAVESTATE_OK);
    EXPECT(peek.version == 0 && peek.version_ok);
    EXPECT(peek.map_id == 42 && peek.leader_level == 15 && peek.story_state == 9);
    EXPECT(peek.module_name.len == 7 && memcmp(peek.module_name.ptr, "Arcanum", 7) == 0);
    EXPECT(peek.leader_name.len == 7 && memcmp(peek.leader_name.ptr, "Arronax", 7) == 0);
    EXPECT(peek.display_name.len == 8 && memcmp(peek.display_name.ptr, "PeekTest", 8) == 0);

    /* Determinism test: two full load->save runs produce byte-identical outputs */
    tbuf tfai = {0};
    bentry_file(&tfai, "data.sav", 8);
    bentry_eof(&tfai);

    tbuf tfaf = {0};
    bi32(&tfaf, 0); bi32(&tfaf, 0);

    arc_savestate st1, st2;
    arc_savestate_init(&st1);
    arc_savestate_init(&st2);

    arc_savestate_load_req lreq = {
        .origin = ARC_SAVESTATE_P1,
        .gsi_buf = gsi.b, .gsi_len = gsi.n,
        .tfai_buf = tfai.b, .tfai_len = tfai.n,
        .tfaf_buf = tfaf.b, .tfaf_len = tfaf.n,
    };
    EXPECT(arc_savestate_load(&st1, &lreq) == ARC_SAVESTATE_OK);
    EXPECT(arc_savestate_load(&st2, &lreq) == ARC_SAVESTATE_OK);

    arc_savestate_save_req sreq = { .origin = ARC_SAVESTATE_P1 };
    arc_savestate_save_out out1 = {0}, out2 = {0};
    EXPECT(arc_savestate_save(&st1, &sreq, &out1) == ARC_SAVESTATE_OK);
    EXPECT(arc_savestate_save(&st2, &sreq, &out2) == ARC_SAVESTATE_OK);

    EXPECT(out1.gsi_len == out2.gsi_len && memcmp(out1.gsi, out2.gsi, out1.gsi_len) == 0);
    EXPECT(out1.tfai_len == out2.tfai_len && memcmp(out1.tfai, out2.tfai, out1.tfai_len) == 0);
    EXPECT(out1.tfaf_len == out2.tfaf_len && memcmp(out1.tfaf, out2.tfaf, out1.tfaf_len) == 0);

    arc_savestate_save_out_free(&out1);
    arc_savestate_save_out_free(&out2);
    arc_savestate_free(&st1);
    arc_savestate_free(&st2);
    free(gsi.b); free(tfai.b); free(tfaf.b);
}

/* ------------------------------------------------------------------------- *
 * Test 7: Review regression coverage (C-1, C-2, I-1, M-1, M-2)
 * ------------------------------------------------------------------------- */
static void test_savestate_review_regressions(void)
{
    /* M-1: arc_savestate_set_gsi NULL-pointer-with-nonzero-len & INT32_MAX checks */
    {
        arc_savestate st;
        arc_savestate_init(&st);

        arc_gsi g;
        memset(&g, 0, sizeof g);
        g.module_name.len = 10;
        g.module_name.ptr = NULL; /* NULL with nonzero len */
        EXPECT(arc_savestate_set_gsi(&st, &g) == ARC_SAVESTATE_EINVAL);

        memset(&g, 0, sizeof g);
        g.leader_name.len = 5;
        g.leader_name.ptr = NULL;
        EXPECT(arc_savestate_set_gsi(&st, &g) == ARC_SAVESTATE_EINVAL);

        memset(&g, 0, sizeof g);
        g.display_name.len = 8;
        g.display_name.ptr = NULL;
        EXPECT(arc_savestate_set_gsi(&st, &g) == ARC_SAVESTATE_EINVAL);

        memset(&g, 0, sizeof g);
        g.module_name.len = (size_t)INT32_MAX + 100u;
        g.module_name.ptr = "valid";
        EXPECT(arc_savestate_set_gsi(&st, &g) == ARC_SAVESTATE_ERANGE);

        arc_savestate_free(&st);
    }

    /* C-2: arc_savestate_save INT32_MAX overflow guard on payload_len / name_len */
    {
        arc_savestate st;
        arc_savestate_init(&st);
        arc_gsi g;
        memset(&g, 0, sizeof g);
        g.module_name.ptr = "Arcanum"; g.module_name.len = 7;
        g.leader_name.ptr = "Hero"; g.leader_name.len = 4;
        g.display_name.ptr = "Test"; g.display_name.len = 4;
        EXPECT(arc_savestate_set_gsi(&st, &g) == ARC_SAVESTATE_OK);

        /* Manually inject an entry with payload_len > INT32_MAX */
        st.entries = calloc(2, sizeof(arc_savestate_entry));
        st.entry_count = 2;
        st.entry_cap = 2;

        st.entries[0].tag = ARC_TFAI_FILE;
        st.entries[0].name = test_strdup("huge.dat");
        st.entries[0].name_len = 8;
        st.entries[0].payload_len = (size_t)INT32_MAX + 1024u;

        st.entries[1].tag = ARC_TFAI_EOF;

        arc_savestate_save_req sreq = { .origin = ARC_SAVESTATE_P1 };
        arc_savestate_save_out sout = {0};
        EXPECT(arc_savestate_save(&st, &sreq, &sout) == ARC_SAVESTATE_ERANGE);
        EXPECT(sout.gsi == NULL && sout.tfai == NULL && sout.tfaf == NULL);

        arc_savestate_free(&st);
    }

    /* M-2: Consecutive loads on same arc_savestate instance without free */
    {
        /* Slot A */
        tbuf gsi_a = {0};
        bi32(&gsi_a, 0); bpstr(&gsi_a, "Arcanum", 7); bpstr(&gsi_a, "HeroA", 5);
        bi32(&gsi_a, 1); bi32(&gsi_a, 0); bi32(&gsi_a, 1000); bi32(&gsi_a, 1); bi32(&gsi_a, 1);
        bi64(&gsi_a, 0); bi32(&gsi_a, 0); bpstr(&gsi_a, "SlotA", 5);

        tbuf tfai_a = {0};
        bentry_file(&tfai_a, "data.sav", 8);
        bentry_eof(&tfai_a);

        tbuf tfaf_a = {0};
        bi32(&tfaf_a, 0); bi32(&tfaf_a, 0);

        /* Slot B */
        tbuf gsi_b = {0};
        bi32(&gsi_b, 0); bpstr(&gsi_b, "Arcanum", 7); bpstr(&gsi_b, "HeroB", 5);
        bi32(&gsi_b, 2); bi32(&gsi_b, 0); bi32(&gsi_b, 2000); bi32(&gsi_b, 1); bi32(&gsi_b, 5);
        bi64(&gsi_b, 0); bi32(&gsi_b, 0); bpstr(&gsi_b, "SlotB", 5);

        tbuf tfai_b = {0};
        bentry_file(&tfai_b, "data.sav", 8);
        bentry_file(&tfai_b, "extra.dat", 4);
        bentry_eof(&tfai_b);

        tbuf tfaf_b = {0};
        bi32(&tfaf_b, 0); bi32(&tfaf_b, 0);
        bu32(&tfaf_b, 0x12345678);

        arc_savestate st;
        arc_savestate_init(&st);

        arc_savestate_load_req req_a = {
            .origin = ARC_SAVESTATE_P1,
            .gsi_buf = gsi_a.b, .gsi_len = gsi_a.n,
            .tfai_buf = tfai_a.b, .tfai_len = tfai_a.n,
            .tfaf_buf = tfaf_a.b, .tfaf_len = tfaf_a.n,
        };
        EXPECT(arc_savestate_load(&st, &req_a) == ARC_SAVESTATE_OK);
        EXPECT(st.gsi.leader_name_len == 5 && memcmp(st.gsi.leader_name, "HeroA", 5) == 0);
        EXPECT(st.entry_count == 2);

        /* Consecutive load without calling arc_savestate_free */
        arc_savestate_load_req req_b = {
            .origin = ARC_SAVESTATE_P1,
            .gsi_buf = gsi_b.b, .gsi_len = gsi_b.n,
            .tfai_buf = tfai_b.b, .tfai_len = tfai_b.n,
            .tfaf_buf = tfaf_b.b, .tfaf_len = tfaf_b.n,
        };
        EXPECT(arc_savestate_load(&st, &req_b) == ARC_SAVESTATE_OK);
        EXPECT(st.gsi.leader_name_len == 5 && memcmp(st.gsi.leader_name, "HeroB", 5) == 0);
        EXPECT(st.entry_count == 3);

        arc_savestate_free(&st);
        free(gsi_a.b); free(tfai_a.b); free(tfaf_a.b);
        free(gsi_b.b); free(tfai_b.b); free(tfaf_b.b);
    }

    /* C-1: Mid-load failure frees already-allocated entries and partial entry fields without leaking under ASan */
    {
        tbuf gsi = {0};
        bi32(&gsi, 0); bpstr(&gsi, "Arcanum", 7); bpstr(&gsi, "Hero", 4);
        bi32(&gsi, 1); bi32(&gsi, 0); bi32(&gsi, 1000); bi32(&gsi, 1); bi32(&gsi, 1);
        bi64(&gsi, 0); bi32(&gsi, 0); bpstr(&gsi, "CorruptMid", 10);

        tbuf tfai = {0};
        bentry_dir(&tfai, "maps");
        bentry_file(&tfai, "valid.dat", 4);
        bentry_file(&tfai, "data2.sav", 16); /* < 32 pairs: arc_data2_open fails */
        bentry_dirend(&tfai);
        bentry_eof(&tfai);

        tbuf tfaf = {0};
        bu32(&tfaf, 0x11223344);
        for (int i = 0; i < 4; i++) bu32(&tfaf, 0); /* 16 bytes for data2.sav */

        arc_savestate st;
        arc_savestate_init(&st);
        arc_savestate_load_req lreq = {
            .origin = ARC_SAVESTATE_P1,
            .gsi_buf = gsi.b, .gsi_len = gsi.n,
            .tfai_buf = tfai.b, .tfai_len = tfai.n,
            .tfaf_buf = tfaf.b, .tfaf_len = tfaf.n,
        };
        EXPECT(arc_savestate_load(&st, &lreq) != ARC_SAVESTATE_OK);
        EXPECT(st.entry_count == 0); /* State preserved clean and empty */

        arc_savestate_free(&st);
        free(gsi.b); free(tfai.b); free(tfaf.b);
    }
}

static void test_slot_dir_roundtrip_and_put_file(void)
{
    char base_dir[256];
    char sub_dir[320];
    const char *tmpdir = getenv("TMPDIR");
    int n = snprintf(base_dir, sizeof base_dir, "%s/arc_savetest_%ld",
                     tmpdir && tmpdir[0] ? tmpdir : "/tmp", (long)getpid());
    if (n < 0 || (size_t)n >= sizeof base_dir) {
        EXPECT(n >= 0 && (size_t)n < sizeof base_dir);
        return;
    }
    snprintf(sub_dir, sizeof sub_dir, "%s/slots", base_dir);

    arc_savestate_gsi ginfo;
    EXPECT(arc_savestate_peek_slot_dir(sub_dir, "Slot0001", &ginfo) == ARC_SAVESTATE_ENOENT);
    EXPECT(arc_savestate_peek_slot_dir(sub_dir, "../bad", &ginfo) == ARC_SAVESTATE_EINVAL);
    EXPECT(arc_savestate_peek_slot_dir(sub_dir, "", &ginfo) == ARC_SAVESTATE_EINVAL);

    arc_savestate wr;
    arc_savestate_init(&wr);

    arc_quest_store qs_wr;
    EXPECT(arc_quest_init(&qs_wr, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&qs_wr, ARC_QUEST_SAT_SET_STORY_STATE, 7, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&qs_wr, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, 50005, 2, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);

    const char *mod = "Arcanum";
    const char *ldr = "Horace McGinley";
    const char *dsp = "Slot 1: Crash Site";
    arc_gsi hdr = {0};
    hdr.version = ARC_GSI_VERSION;
    hdr.version_ok = 1;
    hdr.module_name.ptr = mod;
    hdr.module_name.len = strlen(mod);
    hdr.leader_name.ptr = ldr;
    hdr.leader_name.len = strlen(ldr);
    hdr.map_id = 5000;
    hdr.game_time_days = 3;
    hdr.game_time_ms = 30600000;
    hdr.leader_portrait_id = 12;
    hdr.leader_level = 4;
    hdr.leader_loc = ((int64_t)1234 << 32) | (int64_t)567;
    hdr.story_state = 7;
    hdr.display_name.ptr = dsp;
    hdr.display_name.len = strlen(dsp);
    EXPECT(arc_savestate_set_gsi(&wr, &hdr) == ARC_SAVESTATE_OK);

    const uint8_t blob1[12] = { 'A', 'R', 'C', '1', 1, 2, 3, 4, 0xAA, 0xBB, 0xCC, 0xDD };
    EXPECT(arc_savestate_put_file(&wr, "arcport_session.sav", blob1, sizeof blob1) == ARC_SAVESTATE_OK);
    EXPECT(arc_savestate_put_file(&wr, "bad/path.sav", blob1, sizeof blob1) == ARC_SAVESTATE_EINVAL);

    arc_savestate_save_req sreq = {0};
    sreq.origin = ARC_SAVESTATE_P1;
    sreq.quest_store = &qs_wr;
    EXPECT(arc_savestate_write_slot_dir(&wr, &sreq, sub_dir, "Slot0001") == ARC_SAVESTATE_OK);

    EXPECT(arc_savestate_peek_slot_dir(sub_dir, "Slot0001", &ginfo) == ARC_SAVESTATE_OK);
    EXPECT(ginfo.version_ok == 1);
    EXPECT(strcmp(ginfo.module_name, "Arcanum") == 0);
    EXPECT(strcmp(ginfo.leader_name, "Horace McGinley") == 0);
    EXPECT(strcmp(ginfo.display_name, "Slot 1: Crash Site") == 0);
    EXPECT(ginfo.leader_level == 4);
    EXPECT(ginfo.game_time_days == 3);
    EXPECT(ginfo.game_time_ms == 30600000);
    EXPECT(ginfo.story_state == 7);
    arc_savestate_gsi_free(&ginfo);

    arc_savestate rd;
    arc_savestate_init(&rd);
    arc_quest_store qs_rd;
    EXPECT(arc_quest_init(&qs_rd, NULL) == ARC_QUEST_OK);
    arc_savestate_load_req lopts = {0};
    lopts.origin = ARC_SAVESTATE_P1;
    lopts.quest_store = &qs_rd;
    EXPECT(arc_savestate_read_slot_dir(&rd, sub_dir, "Slot0001", &lopts) == ARC_SAVESTATE_OK);

    const uint8_t *got = NULL;
    size_t got_len = 0;
    EXPECT(arc_savestate_find_file(&rd, "arcport_session.sav", &got, &got_len) == ARC_SAVESTATE_OK);
    EXPECT(got != NULL);
    EXPECT(got_len == sizeof blob1);
    if (got && got_len == sizeof blob1) {
        EXPECT(memcmp(got, blob1, sizeof blob1) == 0);
    }
    int gq_truth = 0;
    EXPECT(arc_quest_eval_cond(&qs_rd, ARC_QUEST_SCT_GLOBAL_QUEST_STATE, 50005, 2, &gq_truth) == ARC_QUEST_OK);
    EXPECT(gq_truth == 1);
    int32_t rd_story = 0;
    EXPECT(arc_quest_export_gsi_story(&qs_rd, &rd_story) == ARC_QUEST_OK);
    EXPECT(rd_story == 7);
    EXPECT(arc_savestate_find_file(&rd, "missing.sav", &got, &got_len) == ARC_SAVESTATE_ENOENT);

    /* Overwrite payload & slot on disk */
    const uint8_t blob2[6] = { 'A', 'R', 'C', '2', 99, 77 };
    EXPECT(arc_savestate_put_file(&rd, "arcport_session.sav", blob2, sizeof blob2) == ARC_SAVESTATE_OK);
    arc_savestate_save_req sreq2 = {0};
    sreq2.origin = ARC_SAVESTATE_P1;
    sreq2.quest_store = &qs_rd;
    EXPECT(arc_savestate_write_slot_dir(&rd, &sreq2, sub_dir, "Slot0001") == ARC_SAVESTATE_OK);

    arc_savestate rd2;
    arc_savestate_init(&rd2);
    EXPECT(arc_savestate_read_slot_dir(&rd2, sub_dir, "Slot0001", NULL) == ARC_SAVESTATE_OK);
    EXPECT(arc_savestate_find_file(&rd2, "arcport_session.sav", &got, &got_len) == ARC_SAVESTATE_OK);
    EXPECT(got != NULL);
    EXPECT(got_len == sizeof blob2);
    if (got && got_len == sizeof blob2) {
        EXPECT(memcmp(got, blob2, sizeof blob2) == 0);
    }

    arc_savestate_free(&wr);
    arc_savestate_free(&rd);
    arc_savestate_free(&rd2);

    char rm_path[400];
    snprintf(rm_path, sizeof rm_path, "%s/Slot0001.gsi", sub_dir); remove(rm_path);
    snprintf(rm_path, sizeof rm_path, "%s/Slot0001.tfai", sub_dir); remove(rm_path);
    snprintf(rm_path, sizeof rm_path, "%s/Slot0001.tfaf", sub_dir); remove(rm_path);
    rmdir(sub_dir);
    rmdir(base_dir);
}

int main(void)
{
    printf("running test_savestate...\n");
    test_untouched_roundtrip_byte_identical();
    test_arc12_original_restore_plan();
    test_mutated_quest_worldmap_coop_roundtrip();
    test_coop_single_player_compat();
    test_corrupt_and_truncated_inputs();
    test_sa19_p2_save_load_denied();
    test_peek_gsi_and_determinism();
    test_savestate_review_regressions();
    test_slot_dir_roundtrip_and_put_file();
    test_savestate_added_regressions();

    if (fails > 0) {
        printf("FAILED (%d failures)\n", fails);
        return 1;
    }
    printf("PASS: all test_savestate tests succeeded\n");
    return 0;
}
