/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PRO reader (SA-04, docs/spec/fmt-pro.md §11.5, B-094/D-100/D-102).
 *
 * Decodes one `.pro` prototype densely: a GameObjectHeader (version 0x00000077)
 * and bitmap, followed by every field whether or not its bitmap bit is set,
 * common bits 0..35 in bit order (bits 36..63 are not written), then the
 * objectType's own fields in bit order exactly per §11.5. arc_pro_parse() owns
 * a copy of the source bytes, so string/array spans stay valid after the caller
 * frees its buffer. */
#include "fmt/pro.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/object.h"
#include "fmt/rdle.h"


static void pro_parse_objectid(const uint8_t *p, arc_pro_objectid *o)
{
    o->oid_type = arc_rd_i16(p + 0x00);
    o->padding2 = arc_rd_i16(p + 0x02);
    o->padding4 = arc_rd_i32(p + 0x04);
    memcpy(o->raw, p, 24);
}

static arc_pro_outcome pro_read_prop(const uint8_t *b, size_t len, size_t *pos_io,
                                     arc_pro_wire_type wt, uint32_t bit,
                                     arc_pro_prop *pr)
{
    size_t pos = *pos_io;
    size_t start = pos;
    memset(pr, 0, sizeof *pr);
    pr->bit = bit;
    pr->type = wt;
    pr->off = start;

    switch (wt) {
    case ARC_PRO_WT_INT32:
        if (len - pos < 4) { return ARC_PRO_TRUNCATED; }
        pr->v.i32 = arc_rd_i32(b + pos);
        pos += 4;
        break;
    case ARC_PRO_WT_FLOAT:
        if (len - pos < 4) { return ARC_PRO_TRUNCATED; }
        pr->v.f32_bits = arc_rd_u32(b + pos);
        pos += 4;
        break;
    case ARC_PRO_WT_RGB24:
        if (len - pos < 3) { return ARC_PRO_TRUNCATED; }
        pr->v.rgb[0] = b[pos];
        pr->v.rgb[1] = b[pos + 1];
        pr->v.rgb[2] = b[pos + 2];
        pos += 3;
        break;
    case ARC_PRO_WT_OBJECTID:
        if (len - pos < 24) { return ARC_PRO_TRUNCATED; }
        pos += 24;
        break;
    case ARC_PRO_WT_HANDLE: {
        if (len - pos < 1) { return ARC_PRO_TRUNCATED; }
        uint8_t presence = b[pos++];
        if (presence != 0 && presence != 1) { return ARC_PRO_INVALID; }
        pr->present = (presence == 1);
        if (pr->present) {
            if (len - pos < 24) { return ARC_PRO_TRUNCATED; }
            pos += 24;
        }
        break;
    }
    case ARC_PRO_WT_INT64: {
        if (len - pos < 1) { return ARC_PRO_TRUNCATED; }
        uint8_t presence = b[pos++];
        if (presence != 0 && presence != 1) { return ARC_PRO_INVALID; }
        pr->present = (presence == 1);
        if (pr->present) {
            if (len - pos < 8) { return ARC_PRO_TRUNCATED; }
            pr->v.i64 = arc_rd_i64(b + pos);
            pos += 8;
        }
        break;
    }
    case ARC_PRO_WT_STRING: {
        if (len - pos < 1) { return ARC_PRO_TRUNCATED; }
        uint8_t presence = b[pos++];
        if (presence != 0 && presence != 1) { return ARC_PRO_INVALID; }
        pr->present = (presence == 1);
        if (pr->present) {
            if (len - pos < 4) { return ARC_PRO_TRUNCATED; }
            int32_t slen = arc_rd_i32(b + pos);
            pos += 4;
            if (slen < 0) { return ARC_PRO_INVALID; }
            unsigned long long total = (unsigned long long)slen + 1ull;
            if ((unsigned long long)(len - pos) < total) { return ARC_PRO_TRUNCATED; }
            if (b[pos + (size_t)slen] != 0) { return ARC_PRO_INVALID; }
            pr->v.str.ptr = (const char *)(b + pos);
            pr->v.str.len = (size_t)slen;
            pos += (size_t)total;
        }
        break;
    }
    case ARC_PRO_WT_INT32_ARRAY:
    case ARC_PRO_WT_UINT32_ARRAY:
    case ARC_PRO_WT_INT64_ARRAY:
    case ARC_PRO_WT_HANDLE_ARRAY:
    case ARC_PRO_WT_SCRIPT_ARRAY:
    case ARC_PRO_WT_QUEST_ARRAY: {
        if (len - pos < 1) { return ARC_PRO_TRUNCATED; }
        uint8_t presence = b[pos++];
        if (presence != 0 && presence != 1) { return ARC_PRO_INVALID; }
        pr->present = (presence == 1);
        if (pr->present) {
            if (len - pos < 12) { return ARC_PRO_TRUNCATED; }
            int32_t size = arc_rd_i32(b + pos);
            int32_t count = arc_rd_i32(b + pos + 4);
            pos += 12;
            if (size < 0 || count < 0) { return ARC_PRO_INVALID; }
            if (wt == ARC_PRO_WT_HANDLE_ARRAY && size != 24) { return ARC_PRO_INVALID; }
            if (wt == ARC_PRO_WT_SCRIPT_ARRAY && size != 12) { return ARC_PRO_INVALID; }
            unsigned long long data = (unsigned long long)size * (unsigned long long)count;
            if ((unsigned long long)(len - pos) < data) { return ARC_PRO_TRUNCATED; }
            pos += (size_t)data;
            if (len - pos < 4) { return ARC_PRO_TRUNCATED; }
            int32_t words = arc_rd_i32(b + pos);
            pos += 4;
            if (words < 0) { return ARC_PRO_INVALID; }
            unsigned long long bits = (unsigned long long)words * 4ull;
            if ((unsigned long long)(len - pos) < bits) { return ARC_PRO_TRUNCATED; }
            pos += (size_t)bits;
            pr->v.arr.size = size;
            pr->v.arr.count = count;
            pr->v.arr.bitset_words = words;
        }
        break;
    }
    default:
        return ARC_PRO_UNKNOWN_BIT;
    }

    pr->len = pos - start;
    *pos_io = pos;
    return ARC_PRO_OK;
}

struct arc_pro {
    uint8_t *copy;
    size_t   len;
    arc_obj  o;
};

int arc_pro_parse(const uint8_t *buf, size_t len,
                  arc_pro_wire_resolver resolver, void *user,
                  arc_pro **out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }

    arc_pro *p = calloc(1, sizeof *p);
    if (!p) { return ARC_FMT_ENOMEM; }
    p->copy = malloc(len ? len : 1);
    if (!p->copy) { free(p); return ARC_FMT_ENOMEM; }
    if (len) { memcpy(p->copy, buf, len); }
    p->len = len;
    *out = p;

    p->o.last_decoded_bit = -1;
    p->o.start = 0;
    p->o.end = 0;

    size_t pos = 0;

    /* --- GameObjectHeader (56 B) --- */
    if (len < 4) {
        p->o.outcome = ARC_PRO_TRUNCATED;
        goto done;
    }
    p->o.version = arc_rd_i32(p->copy);
    pos += 4;

    /* Prototypes accept 0x00000077 only (D-056) */
    if ((uint32_t)p->o.version != ARC_OBJ_VERSION_PRO) {
        p->o.outcome = ARC_PRO_BAD_HEADER;
        goto done;
    }

    if (len - pos < 24) { p->o.outcome = ARC_PRO_TRUNCATED; goto done; }
    pro_parse_objectid(p->copy + pos, &p->o.proto_id);
    pos += 24;

    if (len - pos < 24) { p->o.outcome = ARC_PRO_TRUNCATED; goto done; }
    pro_parse_objectid(p->copy + pos, &p->o.object_id);
    pos += 24;

    if (len - pos < 4) { p->o.outcome = ARC_PRO_TRUNCATED; goto done; }
    p->o.object_type = arc_rd_u32(p->copy + pos);
    p->o.type_valid = 1;
    pos += 4;

    p->o.bitmap_len = arc_obj_bitmap_len(p->o.object_type);
    if (p->o.bitmap_len == 0) {
        p->o.outcome = ARC_PRO_BAD_HEADER;
        goto done;
    }

    p->o.is_prototype = (p->o.proto_id.oid_type == -1);
    if (!p->o.is_prototype) {
        if (len - pos < 2) { p->o.outcome = ARC_PRO_TRUNCATED; goto done; }
        p->o.prop_collection_items = arc_rd_i16(p->copy + pos);
        pos += 2;
    }

    if (len - pos < p->o.bitmap_len) { p->o.outcome = ARC_PRO_TRUNCATED; goto done; }
    memcpy(p->o.bitmap, p->copy + pos, p->o.bitmap_len);
    p->o.bitmap_valid = 1;
    pos += p->o.bitmap_len;

    /* --- Dense property list walk (§11.5) --- */
    for (uint32_t b = 0; b <= 35; b++) {
        arc_pro_wire_type wt;
        if (resolver) {
            wt = resolver(p->o.object_type, b, user);
            if (wt == ARC_PRO_WT_UNKNOWN) {
                p->o.outcome = ARC_PRO_UNKNOWN_BIT;
                p->o.stopped_bit = b;
                p->o.stopped_wire_type = ARC_PRO_WT_UNKNOWN;
                goto done;
            }
        } else {
            wt = arc_pro_dense_wire(p->o.object_type, b);
        }

        arc_pro_prop pr;
        arc_pro_outcome o = pro_read_prop(p->copy, len, &pos, wt, b, &pr);
        if (o != ARC_PRO_OK) {
            p->o.outcome = o;
            p->o.stopped_bit = b;
            p->o.stopped_wire_type = wt;
            goto done;
        }
        p->o.props[p->o.prop_count++] = pr;
        p->o.last_decoded_bit = (int32_t)b;
    }

    for (uint32_t b = 64; b < 160; b++) {
        if (arc_pro_dense_wire(p->o.object_type, b) == ARC_PRO_WT_UNKNOWN) {
            continue;
        }

        arc_pro_wire_type wt;
        if (resolver) {
            wt = resolver(p->o.object_type, b, user);
            if (wt == ARC_PRO_WT_UNKNOWN) {
                p->o.outcome = ARC_PRO_UNKNOWN_BIT;
                p->o.stopped_bit = b;
                p->o.stopped_wire_type = ARC_PRO_WT_UNKNOWN;
                goto done;
            }
        } else {
            wt = arc_pro_dense_wire(p->o.object_type, b);
        }

        arc_pro_prop pr;
        arc_pro_outcome o = pro_read_prop(p->copy, len, &pos, wt, b, &pr);
        if (o != ARC_PRO_OK) {
            p->o.outcome = o;
            p->o.stopped_bit = b;
            p->o.stopped_wire_type = wt;
            goto done;
        }
        p->o.props[p->o.prop_count++] = pr;
        p->o.last_decoded_bit = (int32_t)b;
    }

    p->o.end = pos;
    if (pos == len) {
        p->o.outcome = ARC_PRO_OK;
    } else {
        p->o.outcome = ARC_PRO_TRAILING;
    }
    return arc_obj_outcome_code(p->o.outcome);

done:
    p->o.end = pos;
    return arc_obj_outcome_code(p->o.outcome);
}

void arc_pro_free(arc_pro *p)
{
    if (!p) { return; }
    free(p->copy);
    free(p);
}

int32_t          arc_pro_version(const arc_pro *p)      { return p ? p->o.version : 0; }
const arc_obj   *arc_pro_obj(const arc_pro *p)          { return p ? &p->o : NULL; }
uint32_t         arc_pro_object_type(const arc_pro *p)  { return p ? p->o.object_type : 0; }
int              arc_pro_is_prototype(const arc_pro *p) { return p ? p->o.is_prototype : 0; }
unsigned         arc_pro_bitmap_len(const arc_pro *p)   { return p ? p->o.bitmap_len : 0; }
arc_pro_outcome  arc_pro_result(const arc_pro *p)       { return p ? p->o.outcome : ARC_PRO_BAD_HEADER; }
uint32_t         arc_pro_stopped_bit(const arc_pro *p)         { return p ? p->o.stopped_bit : 0; }
arc_pro_wire_type arc_pro_stopped_wire_type(const arc_pro *p) { return p ? p->o.stopped_wire_type : ARC_PRO_WT_UNKNOWN; }
int32_t          arc_pro_last_decoded_bit(const arc_pro *p)   { return p ? p->o.last_decoded_bit : -1; }
const uint8_t   *arc_pro_bitmap(const arc_pro *p, unsigned *len_out)
{
    if (!p || !p->o.bitmap_valid) {
        if (len_out) { *len_out = 0; }
        return NULL;
    }
    if (len_out) { *len_out = p->o.bitmap_len; }
    return p->o.bitmap;
}
size_t           arc_pro_consumed(const arc_pro *p)     { return p ? p->o.end : 0; }
size_t           arc_pro_total(const arc_pro *p)        { return p ? p->len : 0; }

arc_pro_objectid arc_pro_proto_id(const arc_pro *p)
{
    arc_pro_objectid z; memset(&z, 0, sizeof z);
    return p ? p->o.proto_id : z;
}
arc_pro_objectid arc_pro_object_id(const arc_pro *p)
{
    arc_pro_objectid z; memset(&z, 0, sizeof z);
    return p ? p->o.object_id : z;
}

size_t arc_pro_prop_count(const arc_pro *p) { return p ? p->o.prop_count : 0; }
const arc_pro_prop *arc_pro_prop_at(const arc_pro *p, size_t i)
{
    return (p && i < p->o.prop_count) ? &p->o.props[i] : NULL;
}

const uint8_t *arc_pro_prop_bytes(const arc_pro *p, size_t i, size_t *len_out)
{
    if (len_out) { *len_out = 0; }
    if (!p || i >= p->o.prop_count) { return NULL; }
    const arc_pro_prop *pr = &p->o.props[i];
    if (pr->off > p->len || pr->len > p->len - pr->off) { return NULL; }
    if (len_out) { *len_out = pr->len; }
    return p->copy + pr->off;
}

const uint8_t *arc_pro_bytes(const arc_pro *p, size_t *len_out)
{
    if (len_out) { *len_out = p ? p->len : 0; }
    return p ? p->copy : NULL;
}

static uint32_t pro_rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t pro_rd_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)((unsigned)p[1] << 8);
}

static void classify_oid_pad(const uint8_t *p, arc_pro_probe_info *out)
{
    out->total_oids++;
    uint16_t pad2 = pro_rd_u16(p + 2);
    uint32_t pad4 = pro_rd_u32(p + 4);
    if (pad2 == 0 && pad4 == 0) {
        out->oids_all_zero_pad++;
    } else {
        out->oids_nonzero_pad++;
        if (pad2 == 0 && pad4 != 0) {
            out->oids_pad2_zero_pad4_nonzero++;
        } else if (pad2 != 0 && pad4 == 0) {
            out->oids_pad2_nonzero_pad4_zero++;
        } else {
            out->oids_pad2_nonzero_pad4_nonzero++;
        }
    }
}

int arc_pro_probe(const uint8_t *buf, size_t len, arc_pro_probe_info *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    if (len < 4) { return ARC_FMT_ETRUNC; }

    out->version = pro_rd_u32(buf);

    if (len >= 28) {
        classify_oid_pad(buf + 4, out);
    }
    if (len >= 52) {
        classify_oid_pad(buf + 28, out);

        uint16_t p2_0 = pro_rd_u16(buf + 6);
        uint32_t p4_0 = pro_rd_u32(buf + 8);
        int proto_zero = (p2_0 == 0 && p4_0 == 0);

        uint16_t p2_1 = pro_rd_u16(buf + 30);
        uint32_t p4_1 = pro_rd_u32(buf + 32);
        int obj_zero = (p2_1 == 0 && p4_1 == 0);

        if (proto_zero && obj_zero) {
            out->pad_class = ARC_PRO_PAD_ALL_ZERO;
        } else if (proto_zero && !obj_zero) {
            out->pad_class = ARC_PRO_PAD_HEADER_NONZERO;
        } else if (!proto_zero && obj_zero) {
            out->pad_class = ARC_PRO_PAD_PROTO_NONZERO;
        } else {
            out->pad_class = ARC_PRO_PAD_OTHER_NONZERO;
        }
    }

    arc_pro *p = NULL;
    int rc = arc_pro_parse(buf, len, NULL, NULL, &p);
    (void)rc;
    if (p) {
        out->is_valid_header = 1;
        for (size_t i = 0; i < arc_pro_prop_count(p); i++) {
            const arc_pro_prop *pr = arc_pro_prop_at(p, i);
            size_t plen = 0;
            const uint8_t *v = arc_pro_prop_bytes(p, i, &plen);
            if (pr && v) {
                if (pr->type == ARC_PRO_WT_OBJECTID && plen == 24) {
                    classify_oid_pad(v, out);
                } else if (pr->type == ARC_PRO_WT_HANDLE && pr->present && plen == 25) {
                    classify_oid_pad(v + 1, out);
                } else if (pr->type == ARC_PRO_WT_HANDLE_ARRAY && pr->present && plen >= 13) {
                    for (int32_t j = 0; j < pr->v.arr.count; j++) {
                        if (13 + (size_t)(j + 1) * 24 <= plen) {
                            classify_oid_pad(v + 13 + (size_t)j * 24, out);
                        }
                    }
                }
            }
        }
        arc_pro_free(p);
    }

    return ARC_FMT_OK;
}
