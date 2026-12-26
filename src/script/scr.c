/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SCR reader. See scr.h and docs/spec/script-vm.md (SA-06). */
#include "script/scr.h"

#include <stdlib.h>
#include <string.h>

struct arc_scr {
    uint8_t *copy;         /* owned copy of the input bytes                     */
    size_t   len;          /* copied byte length                                */
    char     description[ARC_SCR_DESC_BYTES + 1];  /* NUL-terminated label      */
    uint32_t hdr_flags;
    uint32_t hdr_counters;
    uint32_t flags;        /* SF_* behaviour bits                               */
    int32_t  num_entries;
    int32_t  max_entries;
    int32_t  ptr;
    size_t   entry_bytes;  /* num_entries * 132 (validated to fit)              */
    size_t   trailing;     /* len - (prefix + entry_bytes)                      */
};

const char *arc_scr_strerror(int code)
{
    switch (code) {
    case ARC_SCR_OK:     return "ok";
    case ARC_SCR_EINVAL: return "bad argument";
    case ARC_SCR_ETRUNC: return "truncated / buffer too small";
    case ARC_SCR_ERANGE: return "entry count out of range";
    case ARC_SCR_ENOMEM: return "out of memory";
    default:             return "unknown error";
    }
}

/* Little-endian byte-wise reads (no alignment assumptions, integer only). */
static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int32_t rd_i32(const uint8_t *p) { return (int32_t)rd_u32(p); }

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

int arc_gos_parse(const uint8_t *buf, size_t len, arc_gos *out)
{
    if (!buf || !out) { return ARC_SCR_EINVAL; }
    if (len < 12) { return ARC_SCR_ETRUNC; }
    out->counters  = rd_u32(buf + 0);
    out->flags     = rd_i32(buf + 4);
    out->script_id = rd_i32(buf + 8);
    return ARC_SCR_OK;
}

int arc_scr_parse(const uint8_t *buf, size_t len, arc_scr **out)
{
    if (!buf || !out) { return ARC_SCR_EINVAL; }
    *out = NULL;

    if (len < ARC_SCR_PREFIX_BYTES) { return ARC_SCR_ETRUNC; }

    int32_t num = rd_i32(buf + 0x34);
    if (num < 0) { return ARC_SCR_ERANGE; }

    /* Byte accounting (SA-06 §2.2): prefix + num*132 must fit the buffer.
     * 64-bit arithmetic so a huge num_entries can never wrap the size check. */
    unsigned long long need = (unsigned long long)ARC_SCR_PREFIX_BYTES +
                              (unsigned long long)num * ARC_SCR_ENTRY_BYTES;
    if (need > (unsigned long long)len) { return ARC_SCR_ETRUNC; }

    arc_scr *s = calloc(1, sizeof *s);
    if (!s) { return ARC_SCR_ENOMEM; }
    s->copy = malloc(len ? len : 1);
    if (!s->copy) { free(s); return ARC_SCR_ENOMEM; }
    memcpy(s->copy, buf, len);
    s->len = len;

    s->hdr_flags    = rd_u32(s->copy + 0x00);
    s->hdr_counters = rd_u32(s->copy + 0x04);
    /* description[40]: a C string, zero-padded; if no NUL, all 40 bytes used. */
    memcpy(s->description, s->copy + 0x08, ARC_SCR_DESC_BYTES);
    s->description[ARC_SCR_DESC_BYTES] = '\0';
    s->flags       = rd_u32(s->copy + 0x30);
    s->num_entries = num;
    s->max_entries = rd_i32(s->copy + 0x38);   /* kept for census; writer drops */
    s->ptr         = rd_i32(s->copy + 0x3C);
    s->entry_bytes = (size_t)num * ARC_SCR_ENTRY_BYTES;
    s->trailing    = len - (ARC_SCR_PREFIX_BYTES + s->entry_bytes);

    *out = s;
    return ARC_SCR_OK;
}

void arc_scr_free(arc_scr *s)
{
    if (!s) { return; }
    free(s->copy);
    free(s);
}

const char *arc_scr_description(const arc_scr *s) { return s ? s->description : ""; }
uint32_t    arc_scr_flags(const arc_scr *s)        { return s ? s->flags : 0; }
int32_t     arc_scr_num_entries(const arc_scr *s)  { return s ? s->num_entries : 0; }
int32_t     arc_scr_max_entries(const arc_scr *s)  { return s ? s->max_entries : 0; }
uint32_t    arc_scr_hdr_flags(const arc_scr *s)    { return s ? s->hdr_flags : 0; }
uint32_t    arc_scr_hdr_counters(const arc_scr *s) { return s ? s->hdr_counters : 0; }
int32_t     arc_scr_ptr(const arc_scr *s)          { return s ? s->ptr : 0; }
size_t      arc_scr_total(const arc_scr *s)        { return s ? s->len : 0; }
size_t      arc_scr_trailing(const arc_scr *s)     { return s ? s->trailing : 0; }

/* Decode the 8 operand slots at `p`: 8 type bytes then 8 i32 values. */
static void read_operands(const uint8_t *p, arc_scr_operands *o)
{
    for (int j = 0; j < ARC_SCR_NOPERANDS; j++) { o->type[j] = p[j]; }
    const uint8_t *v = p + ARC_SCR_NOPERANDS;
    for (int j = 0; j < ARC_SCR_NOPERANDS; j++) { o->value[j] = rd_i32(v + j * 4); }
}

/* Decode a 44-byte ScriptAction at `p`. */
static void read_action(const uint8_t *p, arc_scr_action *a)
{
    a->type = rd_i32(p + 0x00);
    read_operands(p + 0x04, &a->ops);
}

int arc_scr_entry_at(const arc_scr *s, int32_t i, arc_scr_entry *out)
{
    if (!s || !out) { return ARC_SCR_EINVAL; }
    if (i < 0 || i >= s->num_entries) { return ARC_SCR_ERANGE; }
    const uint8_t *p = s->copy + ARC_SCR_PREFIX_BYTES + (size_t)i * ARC_SCR_ENTRY_BYTES;
    out->cond_type = rd_i32(p + 0x00);
    read_operands(p + 0x04, &out->cond);          /* 8+32 = 40 bytes            */
    read_action(p + 0x2C, &out->then_act);        /* then  @ +0x2C (44 B)       */
    read_action(p + 0x58, &out->else_act);        /* else  @ +0x58 (44 B)       */
    return ARC_SCR_OK;
}

static int operands_all_zero(const arc_scr_operands *o)
{
    for (int j = 0; j < ARC_SCR_NOPERANDS; j++) {
        if (o->type[j] != 0 || o->value[j] != 0) { return 0; }
    }
    return 1;
}

int arc_scr_entry_is_empty(const arc_scr_entry *e)
{
    if (!e) { return 0; }
    return e->cond_type == SCT_TRUE && operands_all_zero(&e->cond) &&
           e->then_act.type == SAT_DO_NOTHING && operands_all_zero(&e->then_act.ops) &&
           e->else_act.type == SAT_DO_NOTHING && operands_all_zero(&e->else_act.ops);
}

size_t arc_scr_write(const arc_scr *s, uint8_t *buf, size_t cap)
{
    if (!s) { return 0; }
    size_t need = ARC_SCR_PREFIX_BYTES + s->entry_bytes;
    if (!buf || cap < need) { return need; }

    /* Normalised prefix (SA-06 §2.1): runtime-scratch + pointer written 0,
     * max_entries == num_entries; description + flags preserved verbatim. */
    memset(buf, 0, ARC_SCR_PREFIX_BYTES);
    memcpy(buf + 0x08, s->copy + 0x08, ARC_SCR_DESC_BYTES);  /* description */
    wr_u32(buf + 0x30, s->flags);
    wr_u32(buf + 0x34, (uint32_t)s->num_entries);
    wr_u32(buf + 0x38, (uint32_t)s->num_entries);           /* max == num */
    /* 0x3C ptr already zero. */
    memcpy(buf + ARC_SCR_PREFIX_BYTES, s->copy + ARC_SCR_PREFIX_BYTES, s->entry_bytes);
    return need;
}

int arc_scr_is_trap(const arc_scr *s)
{
    return s && (s->flags & (SF_NONMAGICAL_TRAP | SF_MAGICAL_TRAP)) != 0;
}

int arc_scr_trigger_radius(const arc_scr *s)
{
    if (!s) { return 0; }
    if (s->flags & SF_RADIUS_FIVE)  { return 5; }
    if (s->flags & SF_RADIUS_THREE) { return 3; }
    if (s->flags & SF_RADIUS_TWO)   { return 2; }
    return 0;
}

int arc_scr_has_unknown_flag_bits(const arc_scr *s)
{
    return s && (s->flags & ~(uint32_t)SF_KNOWN_MASK) != 0;
}
