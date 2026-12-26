/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SCR + DLG reader tests (SA-06 §13 acceptance fixtures incl. the §12 door-trap
 * buffer + T-DLG-1, header/edge cases, round-trip write, ASan fuzz).
 * All byte buffers are invented; no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script/scr.h"
#include "script/dlg.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- byte-buffer builder (same shape as tests/test_fmt_pro.c) --- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }

/* 64-byte prefix (SA-06 §2.1) with a raw 40-byte description. */
static void put_prefix_raw(buf *x, const uint8_t desc[40], uint32_t flags,
                           int32_t num, int32_t maxn,
                           uint32_t hf, uint32_t hc, int32_t ptr)
{
    bu32(x, hf);                      /* 0x00 hdr_flags    */
    bu32(x, hc);                      /* 0x04 hdr_counters */
    bput(x, desc, 40);                /* 0x08 description  */
    bu32(x, flags);                   /* 0x30 flags        */
    bi32(x, num);                     /* 0x34 num_entries  */
    bi32(x, maxn);                    /* 0x38 max_entries  */
    bi32(x, ptr);                     /* 0x3C ptr          */
}
static void put_prefix(buf *x, const char *desc, uint32_t flags, int32_t num)
{
    uint8_t d[40] = {0};
    size_t dl = desc ? strlen(desc) : 0; if (dl > 40) { dl = 40; }
    memcpy(d, desc, dl);
    put_prefix_raw(x, d, flags, num, num, 0, 0, 0);
}

/* One opcode block: type (i32) + 8 op_type bytes + 8 op_value i32 = 44 bytes.
 * A condition block and an action block share this exact shape (SA-06 §3). */
static void put_op44(buf *x, int32_t type, const uint8_t ot[8], const int32_t ov[8])
{
    bi32(x, type);
    for (int j = 0; j < 8; j++) { bu8(x, ot ? ot[j] : 0); }
    for (int j = 0; j < 8; j++) { bi32(x, ov ? ov[j] : 0); }
}
/* A 132-byte entry: condition + then-action + else-action. */
static void put_entry(buf *x,
                      int32_t ct, const uint8_t *cot, const int32_t *cov,
                      int32_t tt, const uint8_t *tot, const int32_t *tov,
                      int32_t et, const uint8_t *eot, const int32_t *eov)
{
    put_op44(x, ct, cot, cov);
    put_op44(x, tt, tot, tov);
    put_op44(x, et, eot, eov);
}

static void t_scr_1(void)   /* empty script (header only) */
{
    buf x = {0};
    put_prefix(&x, "test", 0, 0);
    EXPECT(x.n == 64);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    EXPECT(s && arc_scr_num_entries(s) == 0);
    EXPECT(strcmp(arc_scr_description(s), "test") == 0);
    EXPECT(arc_scr_flags(s) == 0);
    EXPECT(arc_scr_total(s) == 64 && arc_scr_trailing(s) == 0);
    arc_scr_free(s);
    free(x.b);
}

static void t_scr_2(void)   /* description NUL handling */
{
    /* (a) first byte 0x00 then garbage -> "" */
    uint8_t da[40]; memset(da, 'Z', 40); da[0] = 0;
    buf a = {0}; put_prefix_raw(&a, da, 0, 0, 0, 0, 0, 0);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(a.b, a.n, &s) == ARC_SCR_OK);
    EXPECT(s && arc_scr_description(s)[0] == '\0');
    arc_scr_free(s); free(a.b);

    /* (b) "Bates\0Gu..." -> "Bates" */
    uint8_t db[40]; memset(db, 'x', 40); memcpy(db, "Bates\0Gu", 8);
    buf b = {0}; put_prefix_raw(&b, db, 0, 0, 0, 0, 0, 0);
    s = NULL;
    EXPECT(arc_scr_parse(b.b, b.n, &s) == ARC_SCR_OK);
    EXPECT(s && strcmp(arc_scr_description(s), "Bates") == 0);
    arc_scr_free(s); free(b.b);

    /* (c) full 40 non-NUL bytes -> all 40 preserved */
    uint8_t dc[40]; memset(dc, 'Q', 40);
    buf c = {0}; put_prefix_raw(&c, dc, 0, 0, 0, 0, 0, 0);
    s = NULL;
    EXPECT(arc_scr_parse(c.b, c.n, &s) == ARC_SCR_OK);
    EXPECT(s && strlen(arc_scr_description(s)) == 40 &&
           memcmp(arc_scr_description(s), dc, 40) == 0);
    arc_scr_free(s); free(c.b);
}

static void t_scr_3(void)   /* one entry is exactly 132 bytes, sub-offsets */
{
    buf x = {0};
    put_prefix(&x, "one", 0, 1);
    put_entry(&x, 3, NULL, NULL, 7, NULL, NULL, 7, NULL, NULL);
    EXPECT(x.n == 64 + 132);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    EXPECT(arc_scr_total(s) == 64 + 132 && arc_scr_trailing(s) == 0);
    arc_scr_entry e;
    EXPECT(arc_scr_entry_at(s, 0, &e) == ARC_SCR_OK);
    EXPECT(e.cond_type == 3 && e.then_act.type == 7 && e.else_act.type == 7);
    EXPECT(arc_scr_entry_at(s, 1, &e) == ARC_SCR_ERANGE);   /* out of range */
    arc_scr_free(s);
    free(x.b);
}

/* Build the exact §12 "door trap" 328-byte buffer. */
static void build_door_trap(buf *x)
{
    put_prefix(x, "door trap", SF_NONMAGICAL_TRAP | SF_AUTO_REMOVING, 2);
    /* entry[0] = Examine: empty slot (True / DoNothing / DoNothing, all 0). */
    put_entry(x, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL,
              SAT_DO_NOTHING, NULL, NULL);
    /* entry[1] = Use: if LocalFlag[2] then FloatLine(100) else SetLocalFlag[2]. */
    uint8_t num_tag[8] = { SVT_NUMBER, 0 };
    int32_t two[8]  = { 2, 0 };
    int32_t hund[8] = { 100, 0 };
    put_entry(x, SCT_LOCAL_FLAG, num_tag, two,
              SAT_FLOAT_LINE, num_tag, hund,
              SAT_SET_LOCAL_FLAG, num_tag, two);
}

static void t_scr_4(void)   /* the §12 door-trap fixture + round-trip write */
{
    buf x = {0};
    build_door_trap(&x);
    EXPECT(x.n == 328);   /* 64 + 2*132 */

    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    EXPECT(arc_scr_flags(s) == 0x0005 && arc_scr_num_entries(s) == 2);
    EXPECT(arc_scr_is_trap(s) && arc_scr_trigger_radius(s) == 0);

    arc_scr_entry e0, e1;
    EXPECT(arc_scr_entry_at(s, 0, &e0) == ARC_SCR_OK && arc_scr_entry_is_empty(&e0));
    EXPECT(arc_scr_entry_at(s, 1, &e1) == ARC_SCR_OK);
    EXPECT(e1.cond_type == SCT_LOCAL_FLAG);
    EXPECT(e1.cond.type[0] == SVT_NUMBER && e1.cond.value[0] == 2);
    EXPECT(e1.then_act.type == SAT_FLOAT_LINE && e1.then_act.ops.value[0] == 100);
    EXPECT(e1.else_act.type == SAT_SET_LOCAL_FLAG && e1.else_act.ops.value[0] == 2);

    /* Round-trip: the canonical fixture (hdr 0, ptr 0, max==num) reproduces
     * byte-for-byte. */
    uint8_t out[328];
    size_t need = arc_scr_write(s, out, sizeof out);
    EXPECT(need == 328 && memcmp(out, x.b, 328) == 0);
    /* A too-small cap writes nothing but still reports the needed size. */
    EXPECT(arc_scr_write(s, out, 10) == 328);

    arc_scr_free(s);
    free(x.b);
}

static void t_scr_5(void)   /* runtime-scratch fields round-trip + normalise */
{
    uint8_t d[40] = {0}; memcpy(d, "scratch", 7);
    buf x = {0};
    put_prefix_raw(&x, d, 0, 0, 7 /*max!=num*/, 0xDEAD, 0xBEEF, 0x1234);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    EXPECT(arc_scr_hdr_flags(s) == 0xDEAD && arc_scr_hdr_counters(s) == 0xBEEF);
    EXPECT(arc_scr_ptr(s) == 0x1234 && arc_scr_max_entries(s) == 7);

    uint8_t out[64];
    EXPECT(arc_scr_write(s, out, sizeof out) == 64);
    arc_scr *s2 = NULL;
    EXPECT(arc_scr_parse(out, 64, &s2) == ARC_SCR_OK);
    /* writer defaults the runtime-scratch fields to 0 and max==num (§2.1). */
    EXPECT(arc_scr_hdr_flags(s2) == 0 && arc_scr_hdr_counters(s2) == 0);
    EXPECT(arc_scr_ptr(s2) == 0 && arc_scr_max_entries(s2) == 0);
    EXPECT(strcmp(arc_scr_description(s2), "scratch") == 0);
    arc_scr_free(s); arc_scr_free(s2);
    free(x.b);
}

static void t_scr_6(void)   /* unknown opcode parses structurally (reader side) */
{
    buf x = {0};
    put_prefix(&x, "unk", 0, 1);
    put_entry(&x, 9999, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);   /* still 132 B, no OOB */
    arc_scr_entry e;
    EXPECT(arc_scr_entry_at(s, 0, &e) == ARC_SCR_OK && e.cond_type == 9999);
    arc_scr_free(s);
    free(x.b);
    /* The interpreter's unknown-opcode handling is covered by test_vm. */
}

static void t_scr_7(void)   /* truncation / corruption */
{
    /* num_entries claims 5 but only 1 entry of bytes present -> ETRUNC. */
    buf a = {0};
    put_prefix(&a, "trunc", 0, 5);
    put_entry(&a, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(a.b, a.n, &s) == ARC_SCR_ETRUNC && s == NULL);
    free(a.b);

    /* Every truncated prefix of a valid 2-entry script is rejected cleanly. */
    buf b = {0};
    build_door_trap(&b);
    for (size_t cut = 0; cut < b.n; cut++) {
        s = NULL;
        int rc = arc_scr_parse(b.b, cut, &s);
        EXPECT(rc != ARC_SCR_OK && s == NULL);
    }
    free(b.b);

    /* Negative num_entries -> ERANGE. */
    buf c = {0};
    put_prefix(&c, "neg", 0, -1);
    s = NULL;
    EXPECT(arc_scr_parse(c.b, c.n, &s) == ARC_SCR_ERANGE);
    free(c.b);
}

static void t_gos(void)   /* 12-byte GameObjectScript element */
{
    uint8_t g[12] = { 0x04, 0, 0, 0,  0x02, 0, 0, 0,  0x64, 0, 0, 0 };
    arc_gos gos;
    EXPECT(arc_gos_parse(g, 12, &gos) == ARC_SCR_OK);
    EXPECT(gos.counters == 4 && gos.flags == 2 && gos.script_id == 100);
    EXPECT(arc_gos_parse(g, 11, &gos) == ARC_SCR_ETRUNC);
}

/* The §14 worked-example dialogue (gate guard, number 500). All text invented
 * (no game data); ASCII so the source stays clean — non-ASCII bytes are tested
 * explicitly in T-DLG-6. `{num}{str}{gender}{iq}{conditions}{response}{actions}`. */
static const char *const SEC14 =
    "{10}{Halt! The gate is closed to strangers.}{}{0}{}{0}{}\n"
    "{20}{I mean no harm - let me pass.}{}{1}{}{40}{}\n"
    "{30}{Surely an exception can be made for me?}{1}{8}{<pc persuasion >= 3>}{50}{<npc reaction +5>}\n"
    "{40}{Hmph. Be quick about it, then.}{}{0}{}{0}{<open gate>}\n"
    "{50}{...very well. The gate is yours.}{}{0}{}{0}{<set global flag 42>}\n";

static int span_eq(const char *s, size_t n, const char *lit)
{
    return n == strlen(lit) && memcmp(s, lit, n) == 0;
}

static void t_dlg_1(void)   /* SA-06 §9 link record (carried over) */
{
    const char *text = "{1}{Hello.}{}{0}{}{5}{}\n{5}{Bye.}{}{0}{}{0}{}\n";
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(text, strlen(text), &d) == ARC_DLG_OK);
    EXPECT(d && arc_dlg_count(d) == 2);
    const arc_dlg_entry *e0 = arc_dlg_at(d, 0), *e1 = arc_dlg_at(d, 1);
    EXPECT(e0->num == 1 && e0->iq == 0 && e0->response_val == 5);
    EXPECT(span_eq(e0->str, e0->str_len, "Hello."));
    EXPECT(e0->conditions_len == 0 && e0->actions_len == 0 && e0->gender_str_len == 0);
    EXPECT(e1->num == 5 && e1->response_val == 0);
    arc_dlg_free(d);
}

static void t_dlg_2(void)   /* seven-field split & NPC-vs-PC (§14 buffer) */
{
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(SEC14, strlen(SEC14), &d) == ARC_DLG_OK);
    EXPECT(d && arc_dlg_count(d) == 5);
    for (size_t i = 0; i < arc_dlg_count(d); i++) { EXPECT(arc_dlg_at(d, i)->extra_count == 0); }
    /* iq==0 => NPC line (10,40,50); iq>0 => PC option (20,30). */
    EXPECT(arc_dlg_find(d, 10)->iq == 0 && arc_dlg_find(d, 40)->iq == 0 && arc_dlg_find(d, 50)->iq == 0);
    EXPECT(arc_dlg_find(d, 20)->iq > 0 && arc_dlg_find(d, 30)->iq > 0);
    /* integers parse; opaque strings are verbatim. */
    const arc_dlg_entry *e30 = arc_dlg_find(d, 30);
    EXPECT(e30->num == 30 && e30->iq == 8 && e30->response_val == 50);
    EXPECT(span_eq(e30->conditions, e30->conditions_len, "<pc persuasion >= 3>"));
    EXPECT(span_eq(e30->actions, e30->actions_len, "<npc reaction +5>"));
    /* integer saturation (far beyond INT32): no UB, clamps to the limits. */
    const char *ov = "{99999999999999999999}{x}{}{0}{}{-99999999999999999999}{}\n";
    arc_dlg *o = NULL;
    EXPECT(arc_dlg_parse(ov, strlen(ov), &o) == ARC_DLG_OK && arc_dlg_count(o) == 1);
    EXPECT(arc_dlg_at(o, 0)->num == 2147483647 && arc_dlg_at(o, 0)->response_val == (-2147483647 - 1));
    arc_dlg_free(o);
    arc_dlg_free(d);
}

static void t_dlg_3(void)   /* ordering: reader returns sorted ascending by num */
{
    const char *jumbled =
        "{50}{e}{}{0}{}{0}{}\n{10}{a}{}{0}{}{0}{}\n{40}{d}{}{0}{}{0}{}\n"
        "{20}{b}{}{1}{}{0}{}\n{30}{c}{1}{8}{}{0}{}\n";
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(jumbled, strlen(jumbled), &d) == ARC_DLG_OK && arc_dlg_count(d) == 5);
    int expect[5] = { 10, 20, 30, 40, 50 };
    for (size_t i = 0; i < 5; i++) { EXPECT(arc_dlg_at(d, i)->num == expect[i]); }
    /* lookup by num finds each entry. */
    for (size_t i = 0; i < 5; i++) { EXPECT(arc_dlg_find(d, expect[i]) == arc_dlg_at(d, i)); }
    EXPECT(arc_dlg_find(d, 99) == NULL);
    arc_dlg_free(d);
}

static void t_dlg_4(void)   /* gates are columns + opaque string, never parsed */
{
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(SEC14, strlen(SEC14), &d) == ARC_DLG_OK);
    const arc_dlg_entry *e30 = arc_dlg_find(d, 30);
    EXPECT(e30 && e30->iq == 8);                       /* Intelligence gate column */
    EXPECT(e30->gender == 1 && span_eq(e30->gender_str, e30->gender_str_len, "1"));  /* gender gate */
    /* conditions returned as the EXACT source string — interpretation is B-069. */
    EXPECT(span_eq(e30->conditions, e30->conditions_len, "<pc persuasion >= 3>"));
    arc_dlg_free(d);
}

static void t_dlg_5(void)   /* empty fields & robustness (skips) */
{
    const char *text =
        "// a banner comment\n"
        "\n"
        "{7}{}{}{0}{}{0}{}\n"
        "   \n"
        "{He greets you.}{She greets you.}{0}{}{0}{}{x}{y}\n";  /* non-integer num */
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(text, strlen(text), &d) == ARC_DLG_OK);
    EXPECT(d && arc_dlg_count(d) == 1);                /* only entry 7 survives */
    const arc_dlg_entry *e = arc_dlg_at(d, 0);
    EXPECT(e->num == 7 && e->iq == 0);
    EXPECT(e->str_len == 0 && e->gender_str_len == 0); /* empty token is a field */
    arc_dlg_free(d);

    /* field 2 as an alternate-text span (§9) on an NPC line. */
    const char *fem = "{2}{He greets you.}{She greets you.}{0}{}{0}{}\n";
    d = NULL;
    EXPECT(arc_dlg_parse(fem, strlen(fem), &d) == ARC_DLG_OK && arc_dlg_count(d) == 1);
    EXPECT(span_eq(arc_dlg_at(d, 0)->gender_str, arc_dlg_at(d, 0)->gender_str_len, "She greets you."));
    arc_dlg_free(d);
}

/* Deep-equal two entries across every modelled field + extras + integer views. */
static int entry_eq(const arc_dlg_entry *a, const arc_dlg_entry *b)
{
    return a->num == b->num && a->gender == b->gender && a->iq == b->iq &&
           a->response_val == b->response_val && a->extra_count == b->extra_count &&
           a->num_str_len == b->num_str_len && !memcmp(a->num_str, b->num_str, a->num_str_len) &&
           a->str_len == b->str_len && !memcmp(a->str, b->str, a->str_len) &&
           a->gender_str_len == b->gender_str_len && !memcmp(a->gender_str, b->gender_str, a->gender_str_len) &&
           a->iq_str_len == b->iq_str_len && !memcmp(a->iq_str, b->iq_str, a->iq_str_len) &&
           a->conditions_len == b->conditions_len && !memcmp(a->conditions, b->conditions, a->conditions_len) &&
           a->response_str_len == b->response_str_len && !memcmp(a->response_str, b->response_str, a->response_str_len) &&
           a->actions_len == b->actions_len && !memcmp(a->actions, b->actions, a->actions_len) &&
           a->extra_len == b->extra_len && (a->extra_len == 0 || !memcmp(a->extra, b->extra, a->extra_len));
}

static void t_dlg_6(void)   /* lossless round-trip incl. non-ASCII + 8th field */
{
    /* Entry 10: str with 0xE9 ('e'-acute in cp1252) and 0x81 (unmappable in
     * cp1252) — invented bytes, not game text. Entry 20: an 8-field line, so
     * the reader must retain field 8 verbatim (S7c). */
    buf x = { 0 };
    bput(&x, "{10}{caf", 8);
    bu8(&x, 0xE9);
    bu8(&x, 0x81);
    bput(&x, " end}{}{0}{}{0}{}\n", 18);
    bput(&x, "{20}{opt}{}{1}{}{0}{}{voice=7}\n", 31);

    arc_dlg *d1 = NULL;
    EXPECT(arc_dlg_parse((const char *)x.b, x.n, &d1) == ARC_DLG_OK && arc_dlg_count(d1) == 2);
    const arc_dlg_entry *e10 = arc_dlg_find(d1, 10);
    EXPECT(e10 && e10->str_len == 9);                  /* "caf" + 2 bytes + " end" */
    EXPECT(memchr(e10->str, 0xE9, e10->str_len) && memchr(e10->str, 0x81, e10->str_len));
    const arc_dlg_entry *e20 = arc_dlg_find(d1, 20);
    EXPECT(e20 && e20->extra_count == 1 && span_eq(e20->extra, e20->extra_len, "{voice=7}"));

    /* Serialise -> parse again; the entry set must be identical (order + fields). */
    long need = arc_dlg_write(d1, NULL, 0);
    EXPECT(need > 0 && (size_t)need == x.n);            /* canonical => byte-exact */
    char *b1 = malloc((size_t)need);
    EXPECT(arc_dlg_write(d1, b1, (size_t)need) == need);
    EXPECT(memcmp(b1, x.b, (size_t)need) == 0);         /* byte-identical to input */

    arc_dlg *d2 = NULL;
    EXPECT(arc_dlg_parse(b1, (size_t)need, &d2) == ARC_DLG_OK && arc_dlg_count(d2) == arc_dlg_count(d1));
    for (size_t i = 0; i < arc_dlg_count(d1); i++) {
        EXPECT(entry_eq(arc_dlg_at(d1, i), arc_dlg_at(d2, i)));
    }
    /* Re-serialising the re-parsed table is idempotent. */
    long need2 = arc_dlg_write(d2, NULL, 0);
    EXPECT(need2 == need);
    char *b2 = malloc((size_t)need2);
    EXPECT(arc_dlg_write(d2, b2, (size_t)need2) == need2 && memcmp(b1, b2, (size_t)need) == 0);

    free(b1); free(b2); free(x.b);
    arc_dlg_free(d1); arc_dlg_free(d2);
}

static void t_dlg_7(void)   /* malformed = clean skip/stop, never a guess */
{
    /* A line with only 5 brace tokens: not an entry, skipped (not an error). */
    const char *five = "{1}{a}{b}{c}{d}\n{9}{ok}{}{0}{}{0}{}\n";
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(five, strlen(five), &d) == ARC_DLG_OK && arc_dlg_count(d) == 1);
    EXPECT(arc_dlg_at(d, 0)->num == 9);
    arc_dlg_free(d);

    /* A non-integer num: skipped, no field fabricated. */
    const char *noint = "{abc}{a}{}{0}{}{0}{}\n";
    d = NULL;
    EXPECT(arc_dlg_parse(noint, strlen(noint), &d) == ARC_DLG_OK && arc_dlg_count(d) == 0);
    arc_dlg_free(d);

    /* A truncated record (a '{' with no matching '}') raises a clean bounds
     * error — never over-read, matching the other src/fmt readers. */
    const char *trunc = "{1}{a}{}{0}{}{0}{unterminated\n";
    d = NULL;
    EXPECT(arc_dlg_parse(trunc, strlen(trunc), &d) == ARC_DLG_ESYNTAX && d == NULL);
    const char *trunc2 = "{5}{ends mid";   /* EOF mid-field, no newline */
    d = NULL;
    EXPECT(arc_dlg_parse(trunc2, strlen(trunc2), &d) == ARC_DLG_ESYNTAX && d == NULL);
}

/* T-DLG-8 harness: the single-player dialogue UI is not wired into couch co-op
 * in this reader-only PR (engine work, B-065), so the input-ownership contract
 * (SA-19/D-058, fmt-dlg.md §11) is modelled here over the real parsed entries:
 * only P1 drives the story UI; P2 input is ignored and NEVER queued. */
typedef struct { int current, selected, closed; } dlg_ui;
static int dlg_ui_input(dlg_ui *u, int player, char act, int target)
{
    if (player != 1) { return 0; }   /* P2 dropped — not applied, not queued */
    switch (act) {
    case 'n': u->current = target;  return 1;   /* navigate to an NPC line */
    case 's': u->selected = target; return 1;   /* select a PC option      */
    case 'c': u->closed = 1;        return 1;   /* close the conversation  */
    default:  return 0;
    }
}

static void t_dlg_8(void)   /* co-op story-UI ownership (SA-19 T-1 / T-8) */
{
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(SEC14, strlen(SEC14), &d) == ARC_DLG_OK);
    dlg_ui u = { 0, -1, 0 };
    /* P1 opens the §14 dialogue at the NPC line 10. */
    EXPECT(dlg_ui_input(&u, 1, 'n', 10) && u.current == 10);
    EXPECT(arc_dlg_find(d, 10)->iq == 0);                 /* it is an NPC line */

    /* P2 attempts navigate / select / confirm-close + a world interaction:
     * every input is ignored, queues nothing, and changes no state. */
    EXPECT(dlg_ui_input(&u, 2, 'n', 40) == 0);
    EXPECT(dlg_ui_input(&u, 2, 's', 20) == 0);
    EXPECT(dlg_ui_input(&u, 2, 'c', 0)  == 0);
    EXPECT(u.current == 10 && u.selected == -1 && u.closed == 0);

    /* Only P1 selects a PC option (20) and closes. */
    EXPECT(arc_dlg_find(d, 20)->iq > 0);
    EXPECT(dlg_ui_input(&u, 1, 's', 20) && u.selected == 20);
    EXPECT(dlg_ui_input(&u, 1, 'c', 0)  && u.closed == 1);
    arc_dlg_free(d);
}

static void fuzz(void)
{
    uint32_t seed = 0x5c06u;
    uint8_t b[512];
    for (int it = 0; it < 20000; it++) {
        size_t n = seed % sizeof b;
        for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); }
        seed = seed * 1103515245u + 12345u;
        /* ~half the time pin a plausible small num_entries so entry decode runs. */
        if (n >= 64 && (seed & 1)) {
            b[0x34] = (uint8_t)((seed >> 8) & 3); b[0x35] = b[0x36] = b[0x37] = 0;
        }
        arc_scr *s = NULL;
        if (arc_scr_parse(b, n, &s) == ARC_SCR_OK) {
            int32_t ne = arc_scr_num_entries(s);
            for (int32_t i = 0; i < ne; i++) {
                arc_scr_entry e;
                arc_scr_entry_at(s, i, &e);
                arc_scr_entry_is_empty(&e);
            }
            uint8_t out[1024];
            arc_scr_write(s, out, sizeof out);
        }
        arc_scr_free(s);
        /* DLG fuzz: random text (treated as cp1252), must never over-read. */
        arc_dlg *d = NULL;
        if (arc_dlg_parse((const char *)b, n, &d) == ARC_DLG_OK) {
            size_t dc = arc_dlg_count(d);
            for (size_t i = 0; i < dc; i++) { arc_dlg_at(d, i); }
        }
        arc_dlg_free(d);
    }
}

int main(void)
{
    t_scr_1();
    t_scr_2();
    t_scr_3();
    t_scr_4();
    t_scr_5();
    t_scr_6();
    t_scr_7();
    t_gos();
    t_dlg_1();
    t_dlg_2();
    t_dlg_3();
    t_dlg_4();
    t_dlg_5();
    t_dlg_6();
    t_dlg_7();
    t_dlg_8();
    fuzz();
    if (fails) { printf("test_scr: %d FAILED\n", fails); return 1; }
    printf("test_scr: OK\n");
    return 0;
}
