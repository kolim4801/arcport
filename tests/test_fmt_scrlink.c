/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for B-089 ScriptArray probe aggregation with synthetic in-memory objects.
 * All bytes invented; no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/object.h"
#include "fmt/rdle.h"
#include "fmt/scrlink.h"

static int fails;
#define EXPECT(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

typedef struct {
    uint8_t *b;
    size_t   n;
    size_t   cap;
} buf;

static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) {
        x->cap = (x->n + n) * 2 + 256;
        x->b = realloc(x->b, x->cap);
    }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}

static void bu32(buf *x, uint32_t v)
{
    uint8_t t[4] = {
        (uint8_t)v,
        (uint8_t)(v >> 8),
        (uint8_t)(v >> 16),
        (uint8_t)(v >> 24)
    };
    bput(x, t, 4);
}

static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu8(buf *x, uint8_t v)  { bput(x, &v, 1); }

static void bi16(buf *x, int16_t v)
{
    bu8(x, (uint8_t)v);
    bu8(x, (uint8_t)((uint16_t)v >> 8));
}

static void bzeros(buf *x, size_t n)
{
    while (n--) { bu8(x, 0); }
}

static void put_objectid(buf *x, int16_t oid_type, int32_t a)
{
    bi16(x, oid_type);
    bzeros(x, 6);
    bi32(x, a);
    bzeros(x, 12);
}

static void t_parse_scr_id(void)
{
    int32_t id = -1;
    EXPECT(arc_scrlink_parse_scr_id("scr\\01000 - Trap.scr", &id) == 1 && id == 1000);
    EXPECT(arc_scrlink_parse_scr_id("data/scr/00005.scr", &id) == 1 && id == 5);
    EXPECT(arc_scrlink_parse_scr_id("modules/Arcanum/scr/1234.scr", &id) == 1 && id == 1234);
    EXPECT(arc_scrlink_parse_scr_id("00000.scr", &id) == 1 && id == 0);
    EXPECT(arc_scrlink_parse_scr_id("scr\\scr_00042.scr", &id) == 1 && id == 42);
    EXPECT(arc_scrlink_parse_scr_id("scr\\s00077.scr", &id) == 1 && id == 77);
    EXPECT(arc_scrlink_parse_scr_id("scr\\2147483647.scr", &id) == 1 && id == 2147483647);

    EXPECT(arc_scrlink_parse_scr_id("scr\\999999999999999999999999999999999999999999.scr", &id) == 0);
    EXPECT(arc_scrlink_parse_scr_id("scr\\2147483648.scr", &id) == 0);
    EXPECT(arc_scrlink_parse_scr_id("scr\\-10.scr", &id) == 0);
    EXPECT(arc_scrlink_parse_scr_id("scr\\test.scr", &id) == 0);
    EXPECT(arc_scrlink_parse_scr_id("", &id) == 0);
    EXPECT(arc_scrlink_parse_scr_id(NULL, &id) == 0);
    EXPECT(arc_scrlink_parse_scr_id("scr\\01000.scr", NULL) == 0);
}

static void t_resolved_scripts(void)
{
    arc_scrlink_state st;
    arc_scrlink_init(&st);

    EXPECT(arc_scrlink_has_resolved_script(&st, 100) == 0);

    EXPECT(arc_scrlink_add_resolved_script(&st, 300) == 0);
    EXPECT(arc_scrlink_add_resolved_script(&st, 100) == 0);
    EXPECT(arc_scrlink_add_resolved_script(&st, 200) == 0);
    EXPECT(arc_scrlink_add_resolved_script(&st, 100) == 0); /* duplicate */

    arc_scrlink_sort_resolved_scripts(&st);
    EXPECT(st.resolved_scripts.count == 3);
    EXPECT(st.resolved_scripts.ids[0] == 100);
    EXPECT(st.resolved_scripts.ids[1] == 200);
    EXPECT(st.resolved_scripts.ids[2] == 300);

    EXPECT(arc_scrlink_has_resolved_script(&st, 100) == 1);
    EXPECT(arc_scrlink_has_resolved_script(&st, 200) == 1);
    EXPECT(arc_scrlink_has_resolved_script(&st, 300) == 1);
    EXPECT(arc_scrlink_has_resolved_script(&st, 400) == 0);
    EXPECT(arc_scrlink_has_resolved_script(&st, 0) == 0);
    EXPECT(arc_scrlink_has_resolved_script(&st, -1) == 0);

    arc_scrlink_free(&st);
}

/* Helper to build a GameObject header */
static void build_obj_header(buf *x, int32_t ver, int16_t proto_oid_type,
                            int32_t proto_num, uint32_t obj_type,
                            int is_prototype, int16_t prop_collection,
                            const uint8_t *bitmap, unsigned bitmap_len)
{
    bi32(x, ver);
    put_objectid(x, proto_oid_type, proto_num);
    put_objectid(x, 2, 0); /* objectId GUID */
    bu32(x, obj_type);
    if (!is_prototype) {
        bi16(x, prop_collection);
    }
    bput(x, bitmap, bitmap_len);
}

/* Helper to append a 12-byte ScriptArray SAR block to buf */
static void append_script_array(buf *x, int present, int32_t count,
                                const uint32_t *counters,
                                const int32_t  *flags,
                                const int32_t  *script_ids)
{
    bu8(x, present ? 1 : 0);
    if (!present) { return; }

    bi32(x, 12);     /* element size must be 12 */
    bi32(x, count);  /* element count */
    bi32(x, 0);      /* bitsetId */

    for (int32_t i = 0; i < count; i++) {
        bu32(x, counters ? counters[i] : 0);
        bi32(x, flags ? flags[i] : 0);
        bi32(x, script_ids ? script_ids[i] : 0);
    }

    bi32(x, 0);      /* bitsetCnt words */
}

static arc_pro_wire_type stop_bit8_resolver(uint32_t object_type, uint32_t bit, void *user)
{
    (void)object_type; (void)user;
    if (bit == 8) { return ARC_PRO_WT_UNKNOWN; }
    return arc_pro_default_wire(object_type, bit, user);
}

static arc_pro_wire_type stop_bit32_resolver(uint32_t object_type, uint32_t bit, void *user)
{
    (void)object_type; (void)user;
    if (bit == 32) { return ARC_PRO_WT_UNKNOWN; }
    return arc_pro_default_wire(object_type, bit, user);
}

static void t_synthetic_aggregation(void)
{
    arc_scrlink_state st;
    arc_scrlink_init(&st);

    /* Setup resolved scripts: 100, 200, 300 */
    arc_scrlink_add_resolved_script(&st, 100);
    arc_scrlink_add_resolved_script(&st, 200);
    arc_scrlink_add_resolved_script(&st, 300);
    arc_scrlink_sort_resolved_scripts(&st);

    static const uint32_t accept_pro[] = { ARC_OBJ_VERSION_PRO };
    static const uint32_t accept_mob[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };

    /* 1. Object 1: PRO object where body decode stops before bit 31 (e.g. unknown bit 8) */
    {
        buf b1 = {0};
        uint8_t bm[20] = {0};
        bm[1] = 0x01; /* bit 8 set -> unknown wire type in test resolver */
        build_obj_header(&b1, ARC_OBJ_VERSION_PRO, -1, 0, 16 /* NPC */, 1, 0, bm, 20);

        arc_obj o;
        arc_obj_parse(b1.b, b1.n, 0, accept_pro, 1, stop_bit8_resolver, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_UNKNOWN_BIT && o.stopped_bit == 8);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_PRO, &o, b1.b, b1.n);
        EXPECT(st.scanned[ARC_SCRLINK_CONTAINER_PRO] == 1);
        EXPECT(st.scanned_total == 1);
        EXPECT(st.stopped_before_script_array[ARC_SCRLINK_CONTAINER_PRO] == 1);
        EXPECT(st.stopped_before_script_array_total == 1);
        EXPECT(st.script_array_present == 0);

        free(b1.b);
    }

    /* 2. Object 2: MOB object with bad header version */
    {
        buf b2 = {0};
        uint8_t bm[12] = {0};
        build_obj_header(&b2, 0x12345678 /* bad version */, 1, 10, 2 /* Container */, 0, 0, bm, 12);

        arc_obj o;
        arc_obj_parse(b2.b, b2.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_BAD_HEADER);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_MOB, &o, b2.b, b2.n);
        EXPECT(st.scanned[ARC_SCRLINK_CONTAINER_MOB] == 1);
        EXPECT(st.scanned_total == 2);
        EXPECT(st.stopped_before_script_array[ARC_SCRLINK_CONTAINER_MOB] == 1);
        EXPECT(st.stopped_before_script_array_total == 2);

        free(b2.b);
    }

    /* 3. Object 3: SEC object without ScriptArray property (bit 31 is 0) */
    {
        buf b3 = {0};
        uint8_t bm[20] = {0};
        bm[0] = 0x02; /* bit 1 = Int64 location */
        build_obj_header(&b3, ARC_OBJ_VERSION_RETAIL, 1, 10, 16 /* NPC */, 0, 0, bm, 20);
        bu8(&b3, 1);  /* Int64 present */
        bi32(&b3, 10); bi32(&b3, 20); /* X=10, Y=20 */

        arc_obj o;
        arc_obj_parse(b3.b, b3.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_OK);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_SEC, &o, b3.b, b3.n);
        EXPECT(st.scanned[ARC_SCRLINK_CONTAINER_SEC] == 1);
        EXPECT(st.scanned_total == 3);
        EXPECT(st.stopped_before_script_array[ARC_SCRLINK_CONTAINER_SEC] == 0);
        EXPECT(st.stopped_before_script_array_total == 2);
        EXPECT(st.script_array_absent == 1);
        EXPECT(st.script_array_present == 0);

        free(b3.b);
    }

    /* 4. Object 4: MOB object with bit 31 set but presence == 0 */
    {
        buf b4 = {0};
        uint8_t bm[20] = {0};
        bm[3] = 0x80; /* bit 31 set */
        build_obj_header(&b4, ARC_OBJ_VERSION_PRO, 1, 10, 16 /* NPC */, 0, 0, bm, 20);
        append_script_array(&b4, 0 /* not present */, 0, NULL, NULL, NULL);

        arc_obj o;
        arc_obj_parse(b4.b, b4.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_OK);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_MOB, &o, b4.b, b4.n);
        EXPECT(st.scanned[ARC_SCRLINK_CONTAINER_MOB] == 2);
        EXPECT(st.scanned_total == 4);
        EXPECT(st.script_array_absent == 2);
        EXPECT(st.script_array_present == 0);

        free(b4.b);
    }

    /* 5. Object 5: MOB object with ScriptArray present (count = 3):
     *    Pos 0: counters = 0,  flags = 0, script_id = 100 (resolved)
     *    Pos 1: counters = 42, flags = 1, script_id = 999 (missing/unresolved)
     *    Pos 2: counters = 42, flags = 0, script_id = 0   (empty script)
     *    Object type: 16 (NPC). */
    {
        buf b5 = {0};
        uint8_t bm[20] = {0};
        bm[3] = 0x80; /* bit 31 set */
        build_obj_header(&b5, ARC_OBJ_VERSION_PRO, 1, 10, 16 /* NPC */, 0, 0, bm, 20);

        uint32_t c5[3] = { 0, 42, 42 };
        int32_t  f5[3] = { 0, 1, 0 };
        int32_t  s5[3] = { 100, 999, 0 };
        append_script_array(&b5, 1, 3, c5, f5, s5);

        arc_obj o;
        arc_obj_parse(b5.b, b5.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_OK);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_MOB, &o, b5.b, b5.n);
        EXPECT(st.scanned[ARC_SCRLINK_CONTAINER_MOB] == 3);
        EXPECT(st.scanned_total == 5);
        EXPECT(st.script_array_present == 1);
        EXPECT(st.script_array_present_by_container[ARC_SCRLINK_CONTAINER_MOB] == 1);

        EXPECT(st.sap_nonzero_script[0] == 1);
        EXPECT(st.sap_nonzero_script[1] == 1);
        EXPECT(st.sap_nonzero_script[2] == 0);

        EXPECT(st.unresolved_script_refs == 1);
        EXPECT(st.unresolved_script_ids.count == 1);
        EXPECT(st.unresolved_script_ids.items[0] == 999);

        /* Check pos stats */
        EXPECT(st.pos_stats[0].elem_count == 1);
        EXPECT(st.pos_stats[0].counters_zero == 1 && st.pos_stats[0].counters_nonzero == 0);
        EXPECT(st.pos_stats[0].counters_distinct.count == 1);
        EXPECT(st.pos_stats[0].flags_zero == 1 && st.pos_stats[0].flags_nonzero == 0);
        EXPECT(st.pos_stats[0].flags_distinct.count == 1);

        EXPECT(st.pos_stats[1].elem_count == 1);
        EXPECT(st.pos_stats[1].counters_zero == 0 && st.pos_stats[1].counters_nonzero == 1);
        EXPECT(st.pos_stats[1].counters_distinct.count == 1);
        EXPECT(st.pos_stats[1].flags_zero == 0 && st.pos_stats[1].flags_nonzero == 1);
        EXPECT(st.pos_stats[1].flags_distinct.count == 1);

        EXPECT(st.pos_stats[2].elem_count == 1);
        EXPECT(st.pos_stats[2].counters_zero == 0 && st.pos_stats[2].counters_nonzero == 1);
        EXPECT(st.pos_stats[2].counters_distinct.count == 1);
        EXPECT(st.pos_stats[2].flags_zero == 1 && st.pos_stats[2].flags_nonzero == 0);
        EXPECT(st.pos_stats[2].flags_distinct.count == 1);

        free(b5.b);
    }

    /* 6. Object 6: SEC object with ScriptArray present (count = 3):
     *    Pos 0: counters = 1,  flags = 0, script_id = 100 (resolved)
     *    Pos 1: counters = 42, flags = 2, script_id = 999 (missing duplicate)
     *    Pos 2: counters = 0,  flags = 0, script_id = 888 (missing new ID)
     *    Object type: 2 (Container). */
    {
        buf b6 = {0};
        uint8_t bm[12] = {0};
        bm[3] = 0x80; /* bit 31 set */
        build_obj_header(&b6, ARC_OBJ_VERSION_RETAIL, 1, 20, 2 /* Container */, 0, 0, bm, 12);

        uint32_t c6[3] = { 1, 42, 0 };
        int32_t  f6[3] = { 0, 2, 0 };
        int32_t  s6[3] = { 100, 999, 888 };
        append_script_array(&b6, 1, 3, c6, f6, s6);

        arc_obj o;
        arc_obj_parse(b6.b, b6.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_OK);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_SEC, &o, b6.b, b6.n);
        EXPECT(st.scanned[ARC_SCRLINK_CONTAINER_SEC] == 2);
        EXPECT(st.scanned_total == 6);
        EXPECT(st.script_array_present == 2);
        EXPECT(st.script_array_present_by_container[ARC_SCRLINK_CONTAINER_SEC] == 1);

        /* SAP nonzero presence: Pos 0 has 2, Pos 1 has 2, Pos 2 has 1 */
        EXPECT(st.sap_nonzero_script[0] == 2);
        EXPECT(st.sap_nonzero_script[1] == 2);
        EXPECT(st.sap_nonzero_script[2] == 1);

        /* Unresolved scripts: 999 was counted again (ref count 2), 888 counted once (ref count 1)
         * Total unresolved refs = 3 (1 from obj 5 + 2 from obj 6).
         * Distinct unresolved IDs = 2 (999 and 888). */
        EXPECT(st.unresolved_script_refs == 3);
        EXPECT(st.unresolved_script_ids.count == 2);

        /* Check distinct counters and flags at pos 0 and pos 1 */
        EXPECT(st.pos_stats[0].elem_count == 2);
        EXPECT(st.pos_stats[0].counters_zero == 1 && st.pos_stats[0].counters_nonzero == 1);
        EXPECT(st.pos_stats[0].counters_distinct.count == 2); /* 0 and 1 */
        EXPECT(st.pos_stats[0].flags_zero == 2 && st.pos_stats[0].flags_nonzero == 0);
        EXPECT(st.pos_stats[0].flags_distinct.count == 1); /* 0 */

        EXPECT(st.pos_stats[1].elem_count == 2);
        EXPECT(st.pos_stats[1].counters_distinct.count == 1); /* 42 repeated */
        EXPECT(st.pos_stats[1].flags_distinct.count == 2);    /* 1 and 2 */

        /* Check crosstab: (3, 16) has 1, (3, 2) has 1 */
        EXPECT(st.crosstab.count == 2);

        free(b6.b);
    }

    /* 7. Object 7: Large array length (e.g. 150 elements) to test bucketing */
    {
        buf b7 = {0};
        uint8_t bm[20] = {0};
        bm[3] = 0x80; /* bit 31 set */
        build_obj_header(&b7, ARC_OBJ_VERSION_PRO, 1, 10, 16 /* NPC */, 0, 0, bm, 20);

        uint32_t c7[150] = {0};
        int32_t  f7[150] = {0};
        int32_t  s7[150] = {0};
        s7[40] = 100; /* over_35 attachment point */
        append_script_array(&b7, 1, 150, c7, f7, s7);

        arc_obj o;
        arc_obj_parse(b7.b, b7.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_OK);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_MOB, &o, b7.b, b7.n);
        EXPECT(st.scanned_total == 7);
        EXPECT(st.script_array_present == 3);
        EXPECT(st.sap_nonzero_script_over_35 == 1);
        EXPECT(st.pos_over_max == (150 - ARC_SCRLINK_MAX_POS));

        free(b7.b);
    }

    /* 8. Object 8: Case 1A - prop_count == 0, stopped at bit > 31 (e.g. unknown bit 32).
     * Passed bit 31 (unset) and must count as script_array_absent, NOT stopped_before. */
    {
        buf b8 = {0};
        uint8_t bm[20] = {0};
        bm[4] = 0x01; /* bit 32 set (byte 4, bit 0). Bits 0..31 are all 0 */
        build_obj_header(&b8, ARC_OBJ_VERSION_PRO, 1, 10, 16 /* NPC */, 0, 0, bm, 20);

        arc_obj o;
        arc_obj_parse(b8.b, b8.n, 0, accept_mob, 2, stop_bit32_resolver, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_UNKNOWN_BIT && o.stopped_bit == 32);
        EXPECT(o.prop_count == 0);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_MOB, &o, b8.b, b8.n);
        EXPECT(st.scanned_total == 8);
        EXPECT(st.stopped_before_script_array_total == 2); /* unchanged from obj 1 + 2 */
        EXPECT(st.script_array_absent == 3); /* incremented from 2 to 3 */
        EXPECT(st.script_array_present == 3); /* unchanged */

        free(b8.b);
    }

    /* 9. Object 9: Case 1B - stopped AT bit 31 (failed inside ScriptArray due to truncation).
     * Must count as stopped_before_script_array, NOT absent. */
    {
        buf b9 = {0};
        uint8_t bm[20] = {0};
        bm[3] = 0x80; /* bit 31 set */
        build_obj_header(&b9, ARC_OBJ_VERSION_PRO, 1, 10, 16 /* NPC */, 0, 0, bm, 20);
        bu8(&b9, 1);  /* presence = 1, but truncated (missing 12-byte SAR header) */

        arc_obj o;
        arc_obj_parse(b9.b, b9.n, 0, accept_pro, 1, NULL, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_TRUNCATED && o.stopped_bit == 31);

        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_PRO, &o, b9.b, b9.n);
        EXPECT(st.scanned_total == 9);
        EXPECT(st.stopped_before_script_array[ARC_SCRLINK_CONTAINER_PRO] == 2);
        EXPECT(st.stopped_before_script_array_total == 3); /* incremented! */
        EXPECT(st.script_array_absent == 3); /* unchanged */

        free(b9.b);
    }

    /* 10. Object 10: Case 2 - Malformed ScriptArray (element size != 12, count > (len-13)/12, or buf truncated).
     * Must count in script_array_malformed, NOT script_array_present or histograms. */
    {
        buf b10 = {0};
        uint8_t bm[20] = {0};
        bm[3] = 0x80; /* bit 31 set */
        build_obj_header(&b10, ARC_OBJ_VERSION_PRO, 1, 10, 16 /* NPC */, 0, 0, bm, 20);
        append_script_array(&b10, 1, 1, NULL, NULL, NULL);

        arc_obj o;
        arc_obj_parse(b10.b, b10.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(o.outcome == ARC_PRO_OK);

        /* 10a: Tamper element size to 4 (not 12) */
        arc_obj o_bad = o;
        o_bad.props[0].v.arr.size = 4;
        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_MOB, &o_bad, b10.b, b10.n);
        EXPECT(st.script_array_malformed == 1);
        EXPECT(st.script_array_present == 3); /* unchanged */

        /* 10b: Tamper count to exceed (len - 13) / 12 */
        o_bad = o;
        o_bad.props[0].v.arr.count = 500;
        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_MOB, &o_bad, b10.b, b10.n);
        EXPECT(st.script_array_malformed == 2);
        EXPECT(st.script_array_present == 3); /* unchanged */

        /* 10c: Buffer truncated below off + len */
        arc_scrlink_add_object(&st, ARC_SCRLINK_CONTAINER_MOB, &o, b10.b, o.props[0].off + 5);
        EXPECT(st.script_array_malformed == 3);
        EXPECT(st.script_array_present == 3); /* unchanged */

        free(b10.b);
    }

    /* Verify report output format */
    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_scrlink_print(&st, mem);
        rewind(mem);
        char out[4096];
        size_t n = fread(out, 1, sizeof out - 1, mem);
        out[n] = '\0';
        fclose(mem);

        EXPECT(strstr(out, "probe scrlink: scanned objects pro=2 mob=8 sec=2 total=12") != NULL);
        EXPECT(strstr(out, "probe scrlink: stopped before ScriptArray bit pro=2 mob=1 sec=0 total=3") != NULL);
        EXPECT(strstr(out, "probe scrlink: ScriptArray present=3 (pro=0 mob=2 sec=1) absent=3 malformed=3") != NULL);
        EXPECT(strstr(out, "probe scrlink: array_length histogram (len=count):") != NULL);
        EXPECT(strstr(out, " 3=2") != NULL);
        EXPECT(strstr(out, " [129..192]=1") != NULL);
        EXPECT(strstr(out, "probe scrlink: SAP nonzero script_id (index=count):") != NULL);
        EXPECT(strstr(out, " 0=2 1=2 2=1") != NULL);
        EXPECT(strstr(out, " over_35=1") != NULL);
        EXPECT(strstr(out, "probe scrlink: unresolved_scripts: refs_checked=6 unresolved_refs=3 unresolved_distinct=2") != NULL);
        EXPECT(strstr(out, "probe scrlink: element_position_counters_flags") != NULL);
        EXPECT(strstr(out, " 0=(3,2,2,3,1)") != NULL);
        EXPECT(strstr(out, "probe scrlink: cross_tab array_length vs object_type (len,type=count):") != NULL);
        EXPECT(strstr(out, " (3,2)=1 (3,16)=1 ([129..192],16)=1") != NULL);
    }

    arc_scrlink_free(&st);
}

int main(void)
{
    t_parse_scr_id();
    t_resolved_scripts();
    t_synthetic_aggregation();

    if (fails) {
        printf("test_fmt_scrlink: %d test(s) failed\n", fails);
        return 1;
    }
    printf("test_fmt_scrlink: all tests passed\n");
    return 0;
}
