/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-17 save-game container reader. See save.h and docs/spec/fmt-save.md. */
#include "fmt/save.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/rdle.h"

/* ======================================================================== *
 * §2 `.tfai` index
 * ======================================================================== */

struct arc_tfai {
    arc_tfai_entry *ent;      /* every entry in stream order                   */
    size_t          n, cap;
    size_t          file_count;
    uint64_t        total_size;
    size_t          trailing_bytes;
};

static int tfai_push(arc_tfai *ix, const arc_tfai_entry *e)
{
    if (ix->n == ix->cap) {
        size_t nc = ix->cap ? ix->cap * 2 : 16;
        arc_tfai_entry *p = realloc(ix->ent, nc * sizeof *p);
        if (!p) { return ARC_FMT_ENOMEM; }
        ix->ent = p; ix->cap = nc;
    }
    ix->ent[ix->n++] = *e;
    return ARC_FMT_OK;
}

/* Build a '/'-joined full path from the open directory-name stack + a leaf. */
static char *tfai_build_path(char **dirstack, unsigned depth, const char *leaf)
{
    size_t total = 0;
    for (unsigned i = 0; i < depth; i++) { total += strlen(dirstack[i]) + 1; }
    total += strlen(leaf) + 1;
    char *p = malloc(total);
    if (!p) { return NULL; }
    size_t o = 0;
    for (unsigned i = 0; i < depth; i++) {
        size_t l = strlen(dirstack[i]);
        memcpy(p + o, dirstack[i], l); o += l;
        p[o++] = '/';
    }
    size_t ll = strlen(leaf);
    memcpy(p + o, leaf, ll); o += ll;
    p[o] = '\0';
    return p;
}

/* Read an i32 length-prefixed ASCII name; returns a fresh NUL-terminated copy
 * (caller frees) or NULL on bounds/overflow error (sets *rc). */
static char *tfai_read_name(const uint8_t *b, size_t len, size_t *pos,
                            uint32_t *name_len, int *rc)
{
    if (len - *pos < 4) { *rc = ARC_FMT_ETRUNC; return NULL; }
    int32_t nl = arc_rd_i32(b + *pos); *pos += 4;
    if (nl < 0) { *rc = ARC_FMT_ERANGE; return NULL; }
    if ((uint64_t)nl > (uint64_t)(len - *pos)) { *rc = ARC_FMT_ETRUNC; return NULL; }
    char *s = malloc((size_t)nl + 1);
    if (!s) { *rc = ARC_FMT_ENOMEM; return NULL; }
    memcpy(s, b + *pos, (size_t)nl);
    s[nl] = '\0';
    *pos += (size_t)nl;
    *name_len = (uint32_t)nl;
    *rc = ARC_FMT_OK;
    return s;
}

#define TFAI_MAX_DEPTH 256   /* nesting cap — a save tree is only a few levels   */

int arc_tfai_parse(const uint8_t *buf, size_t len, arc_tfai **out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    arc_tfai *ix = calloc(1, sizeof *ix);
    if (!ix) { return ARC_FMT_ENOMEM; }
    *out = ix;

    char *dirstack[TFAI_MAX_DEPTH];
    unsigned depth = 0;
    size_t pos = 0;
    int rc = ARC_FMT_OK;
    int saw_eof = 0;

    while (pos < len) {
        if (len - pos < 4) { rc = ARC_FMT_ETRUNC; break; }
        uint32_t tag = arc_rd_u32(buf + pos); pos += 4;
        arc_tfai_entry e;
        memset(&e, 0, sizeof e);
        e.depth = depth;

        if (tag == ARC_TFAI_FILE) {
            e.tag = ARC_TFAI_FILE;
            e.name = tfai_read_name(buf, len, &pos, &e.name_len, &rc);
            if (!e.name) { break; }
            if (len - pos < 4) { free(e.name); rc = ARC_FMT_ETRUNC; break; }
            e.size = arc_rd_i32(buf + pos); pos += 4;
            if (e.size < 0) { free(e.name); rc = ARC_FMT_ERANGE; break; }
            /* Running-sum .tfaf offset (§2.2); guard the u64 add. */
            if (ix->total_size > UINT64_MAX - (uint64_t)e.size) {
                free(e.name); rc = ARC_FMT_ERANGE; break;
            }
            e.offset = ix->total_size;
            e.path = tfai_build_path(dirstack, depth, e.name);
            if (!e.path) { free(e.name); rc = ARC_FMT_ENOMEM; break; }
            ix->total_size += (uint64_t)e.size;
            if ((rc = tfai_push(ix, &e)) != ARC_FMT_OK) { free(e.name); free(e.path); break; }
            ix->file_count++;
        } else if (tag == ARC_TFAI_DIR) {
            if (depth >= TFAI_MAX_DEPTH) { rc = ARC_FMT_ERANGE; break; }
            e.tag = ARC_TFAI_DIR;
            e.name = tfai_read_name(buf, len, &pos, &e.name_len, &rc);
            if (!e.name) { break; }
            if ((rc = tfai_push(ix, &e)) != ARC_FMT_OK) { free(e.name); break; }
            dirstack[depth++] = e.name;   /* borrow the entry's owned name       */
        } else if (tag == ARC_TFAI_DIREND) {
            if (depth == 0) { rc = ARC_FMT_ERANGE; break; }  /* unbalanced close  */
            depth--;
            e.tag = ARC_TFAI_DIREND; e.depth = depth;
            if ((rc = tfai_push(ix, &e)) != ARC_FMT_OK) { break; }
        } else if (tag == ARC_TFAI_EOF) {
            e.tag = ARC_TFAI_EOF;
            if ((rc = tfai_push(ix, &e)) != ARC_FMT_OK) { break; }
            saw_eof = 1;
            break;
        } else {
            rc = ARC_FMT_ERANGE;   /* unknown tag                                */
            break;
        }
    }

    if (rc == ARC_FMT_OK && (!saw_eof || depth != 0)) {
        /* Ran off the end without EOF, or a Directory was never closed (§2). */
        rc = ARC_FMT_ETRUNC;
    }
    if (rc == ARC_FMT_OK && saw_eof) {
        ix->trailing_bytes = len - pos;
    }
    return rc;
}

void arc_tfai_free(arc_tfai *ix)
{
    if (!ix) { return; }
    for (size_t i = 0; i < ix->n; i++) {
        free(ix->ent[i].name);
        free(ix->ent[i].path);
    }
    free(ix->ent);
    free(ix);
}

size_t arc_tfai_entry_count(const arc_tfai *ix) { return ix ? ix->n : 0; }

const arc_tfai_entry *arc_tfai_entry_at(const arc_tfai *ix, size_t i)
{
    return (ix && i < ix->n) ? &ix->ent[i] : NULL;
}

size_t arc_tfai_file_count(const arc_tfai *ix) { return ix ? ix->file_count : 0; }

const arc_tfai_entry *arc_tfai_file_at(const arc_tfai *ix, size_t i)
{
    if (!ix) { return NULL; }
    size_t seen = 0;
    for (size_t k = 0; k < ix->n; k++) {
        if (ix->ent[k].tag == ARC_TFAI_FILE) {
            if (seen == i) { return &ix->ent[k]; }
            seen++;
        }
    }
    return NULL;
}

uint64_t arc_tfai_total_size(const arc_tfai *ix) { return ix ? ix->total_size : 0; }
size_t   arc_tfai_trailing_bytes(const arc_tfai *ix) { return ix ? ix->trailing_bytes : 0; }

/* Re-emit the index: tag (+ name_len + name [+ size for FILE]) per entry. */
int arc_tfai_write(const arc_tfai *ix, uint8_t **out, size_t *out_len)
{
    if (!ix || !out || !out_len) { return ARC_FMT_EINVAL; }
    size_t total = 0;
    for (size_t i = 0; i < ix->n; i++) {
        const arc_tfai_entry *e = &ix->ent[i];
        total += 4;                               /* tag                        */
        if (e->tag == ARC_TFAI_FILE) { total += 4 + e->name_len + 4; }
        else if (e->tag == ARC_TFAI_DIR) { total += 4 + e->name_len; }
    }
    uint8_t *p = malloc(total ? total : 1);
    if (!p) { return ARC_FMT_ENOMEM; }
    size_t o = 0;
    for (size_t i = 0; i < ix->n; i++) {
        const arc_tfai_entry *e = &ix->ent[i];
        uint32_t tag = (uint32_t)e->tag;
        p[o] = (uint8_t)tag; p[o+1] = (uint8_t)(tag>>8);
        p[o+2] = (uint8_t)(tag>>16); p[o+3] = (uint8_t)(tag>>24); o += 4;
        if (e->tag == ARC_TFAI_FILE || e->tag == ARC_TFAI_DIR) {
            uint32_t nl = e->name_len;
            p[o] = (uint8_t)nl; p[o+1] = (uint8_t)(nl>>8);
            p[o+2] = (uint8_t)(nl>>16); p[o+3] = (uint8_t)(nl>>24); o += 4;
            memcpy(p + o, e->name, e->name_len); o += e->name_len;
            if (e->tag == ARC_TFAI_FILE) {
                uint32_t sz = (uint32_t)e->size;
                p[o] = (uint8_t)sz; p[o+1] = (uint8_t)(sz>>8);
                p[o+2] = (uint8_t)(sz>>16); p[o+3] = (uint8_t)(sz>>24); o += 4;
            }
        }
    }
    *out = p; *out_len = total;
    return ARC_FMT_OK;
}

/* ======================================================================== *
 * §3 `.tfaf`
 * ======================================================================== */

int arc_tfaf_check(const arc_tfai *ix, size_t tfaf_len)
{
    if (!ix) { return ARC_FMT_EINVAL; }
    return (ix->total_size == (uint64_t)tfaf_len) ? ARC_FMT_OK : ARC_FMT_ETRUNC;
}

int arc_tfaf_extract(const arc_tfai_entry *file, const uint8_t *tfaf,
                     size_t tfaf_len, const uint8_t **ptr, size_t *plen)
{
    if (!file || !tfaf || !ptr || !plen) { return ARC_FMT_EINVAL; }
    if (file->tag != ARC_TFAI_FILE) { return ARC_FMT_EINVAL; }
    uint64_t end = file->offset + (uint64_t)file->size;
    if (end < file->offset || end > (uint64_t)tfaf_len) { return ARC_FMT_ETRUNC; }
    *ptr = tfaf + file->offset;
    *plen = (size_t)file->size;
    return ARC_FMT_OK;
}

/* ======================================================================== *
 * §4 `.gsi`
 * ======================================================================== */

/* Read one PString span. Advances *pos; ARC_FMT_E* on a bad/overrun length. */
static int gsi_pstr(const uint8_t *b, size_t len, size_t *pos, arc_gsi_str *s)
{
    if (len - *pos < 4) { return ARC_FMT_ETRUNC; }
    int32_t sl = arc_rd_i32(b + *pos); *pos += 4;
    if (sl < 0) { return ARC_FMT_ERANGE; }
    if ((uint64_t)sl > (uint64_t)(len - *pos)) { return ARC_FMT_ETRUNC; }
    s->ptr = (const char *)(b + *pos);
    s->len = (size_t)sl;
    *pos += (size_t)sl;
    return ARC_FMT_OK;
}

int arc_gsi_parse(const uint8_t *buf, size_t len, arc_gsi *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    size_t pos = 0;
    int rc;

    if (len - pos < 4) { return ARC_FMT_ETRUNC; }
    out->version = arc_rd_i32(buf + pos); pos += 4;
    out->version_ok = (out->version == ARC_GSI_VERSION);

    if ((rc = gsi_pstr(buf, len, &pos, &out->module_name)) != ARC_FMT_OK) { return rc; }
    if ((rc = gsi_pstr(buf, len, &pos, &out->leader_name)) != ARC_FMT_OK) { return rc; }

    if (len - pos < 4) { return ARC_FMT_ETRUNC; }
    out->map_id = arc_rd_i32(buf + pos); pos += 4;
    if (len - pos < 4) { return ARC_FMT_ETRUNC; }
    out->game_time_days = arc_rd_i32(buf + pos); pos += 4;
    if (len - pos < 4) { return ARC_FMT_ETRUNC; }
    out->game_time_ms = arc_rd_i32(buf + pos); pos += 4;
    if (len - pos < 4) { return ARC_FMT_ETRUNC; }
    out->leader_portrait_id = arc_rd_i32(buf + pos); pos += 4;
    if (len - pos < 4) { return ARC_FMT_ETRUNC; }
    out->leader_level = arc_rd_i32(buf + pos); pos += 4;
    if (len - pos < 8) { return ARC_FMT_ETRUNC; }
    out->leader_loc = arc_rd_i64(buf + pos); pos += 8;
    if (len - pos < 4) { return ARC_FMT_ETRUNC; }
    out->story_state = arc_rd_i32(buf + pos); pos += 4;

    if ((rc = gsi_pstr(buf, len, &pos, &out->display_name)) != ARC_FMT_OK) { return rc; }

    out->consumed = pos;
    /* The three PString lengths + fixed i32/i64 fields should account for the
     * whole file (§4 / §16 check 3); trailing bytes are a clean codec error. */
    return (pos == len) ? ARC_FMT_OK : ARC_FMT_ECODEC;
}

void arc_gsi_loc_unpack(int64_t loc, uint32_t *x, uint32_t *y)
{
    uint64_t u = (uint64_t)loc;
    if (x) { *x = (uint32_t)(u & 0xFFFFFFFFu); }
    if (y) { *y = (uint32_t)(u >> 32); }
}

/* ======================================================================== *
 * §5 classification
 * ======================================================================== */

static int ends_ci(const char *s, const char *suf)
{
    size_t ls = strlen(s), lf = strlen(suf);
    if (ls < lf) { return 0; }
    for (size_t i = 0; i < lf; i++) {
        char a = s[ls - lf + i], b = suf[i];
        if (a >= 'A' && a <= 'Z') { a = (char)(a - 'A' + 'a'); }
        if (b >= 'A' && b <= 'Z') { b = (char)(b - 'A' + 'a'); }
        if (a != b) { return 0; }
    }
    return 1;
}

static int eq_ci(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') { x = (char)(x - 'A' + 'a'); }
        if (y >= 'A' && y <= 'Z') { y = (char)(y - 'A' + 'a'); }
        if (x != y) { return 0; }
    }
    return *a == *b;
}

static const char *path_basename(const char *p)
{
    const char *b = p;
    for (const char *c = p; *c; c++) { if (*c == '\\' || *c == '/') { b = c + 1; } }
    return b;
}

arc_save_category arc_save_classify(const char *path)
{
    if (!path) { return ARC_SAVE_RAW; }
    const char *base = path_basename(path);
    /* Map state: ≥5 segments, seg0=="modules", seg2=="maps" (§5). */
    {
        const char *seg[3] = { NULL, NULL, NULL };
        int nseg = 0;
        const char *start = path;
        size_t seglen[3] = { 0, 0, 0 };
        for (const char *c = path; ; c++) {
            if (*c == '\\' || *c == '/' || *c == '\0') {
                if (nseg < 3) { seg[nseg] = start; seglen[nseg] = (size_t)(c - start); }
                nseg++;
                start = c + 1;
                if (*c == '\0') { break; }
            }
        }
        if (nseg >= 5 && seg[0] && seglen[0] == 7 && seg[2] && seglen[2] == 4) {
            char s0[8], s2[5];
            memcpy(s0, seg[0], 7); s0[7] = '\0';
            memcpy(s2, seg[2], 4); s2[4] = '\0';
            if (eq_ci(s0, "modules") && eq_ci(s2, "maps")) { return ARC_SAVE_MAPSTATE; }
        }
    }
    if (ends_ci(path, ".mes")) { return ARC_SAVE_MES; }
    if (ends_ci(path, ".tmf")) { return ARC_SAVE_TMF; }
    if (eq_ci(base, "data.sav"))  { return ARC_SAVE_DATASAV; }
    if (eq_ci(base, "data2.sav")) { return ARC_SAVE_DATA2SAV; }
    return ARC_SAVE_RAW;   /* incl. coop.sav, Anim.dat, TimeEvent.dat, GUID dat */
}

/* ======================================================================== *
 * §6.2 `mobile.md`
 * ======================================================================== */

struct arc_save_md {
    uint8_t            *copy;
    size_t              len;
    arc_save_md_record *rec;
    size_t              n, cap;
    int                 ok;
    size_t              consumed;
};

/* Parse a 24-byte ObjectID (SA-04 §2.1) into *o, preserving raw bytes. */
static void md_objectid(const uint8_t *p, arc_pro_objectid *o)
{
    memset(o, 0, sizeof *o);
    o->oid_type = arc_rd_i16(p + 0x00);
    o->padding2 = arc_rd_i16(p + 0x02);
    o->padding4 = arc_rd_i32(p + 0x04);
    memcpy(o->raw, p, 24);
}

static int md_push(arc_save_md *md, const arc_save_md_record *r)
{
    if (md->n == md->cap) {
        size_t nc = md->cap ? md->cap * 2 : 8;
        arc_save_md_record *p = realloc(md->rec, nc * sizeof *p);
        if (!p) { return ARC_FMT_ENOMEM; }
        md->rec = p; md->cap = nc;
    }
    md->rec[md->n++] = *r;
    return ARC_FMT_OK;
}

int arc_save_md_parse(const uint8_t *buf, size_t len,
                      arc_pro_wire_resolver resolver, void *user,
                      arc_save_md **out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    arc_save_md *md = calloc(1, sizeof *md);
    if (!md) { return ARC_FMT_ENOMEM; }
    md->copy = malloc(len ? len : 1);
    if (!md->copy) { free(md); return ARC_FMT_ENOMEM; }
    if (len) { memcpy(md->copy, buf, len); }
    md->len = len;
    *out = md;

    int rc = ARC_FMT_OK;
    size_t pos = 0;
    while (pos < len) {
        size_t rec_off = pos;
        /* Fixed prologue: object_id(24) + version(4) + START(4) = 32 bytes. */
        if (len - pos < 32) { rc = ARC_FMT_ETRUNC; break; }
        arc_save_md_record r;
        memset(&r, 0, sizeof r);
        md_objectid(md->copy + pos, &r.object_id);
        r.version = arc_rd_u32(md->copy + pos + 0x18);
        uint32_t start = arc_rd_u32(md->copy + pos + 0x1C);
        if (start != ARC_SAVE_MD_START) { rc = ARC_FMT_ECODEC; break; }
        size_t body_off = pos + 0x20;

        /* Temporarily overwrite the 4-byte START slot at body_off-4 with the
         * version dword so [version | body] is contiguous in md->copy, decode
         * in place via the shared codec, then restore START. Avoids an O(n^2)
         * scratch copy across records. */
        uint8_t *slot = md->copy + body_off - 4;
        slot[0] = (uint8_t)r.version;         slot[1] = (uint8_t)(r.version >> 8);
        slot[2] = (uint8_t)(r.version >> 16); slot[3] = (uint8_t)(r.version >> 24);

        static const uint32_t accept[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
        arc_obj o;
        arc_obj_parse(md->copy, len, body_off - 4, accept, 2, resolver, user, &o);

        slot[0] = (uint8_t)start;         slot[1] = (uint8_t)(start >> 8);
        slot[2] = (uint8_t)(start >> 16); slot[3] = (uint8_t)(start >> 24);

        r.obj_outcome = o.outcome;
        r.object_type = o.object_type;
        r.is_prototype = o.is_prototype;
        r.prop_collection_items = o.prop_collection_items;
        r.prop_count = o.prop_count;
        if (o.outcome != ARC_PRO_OK) {
            /* Body did not decode cleanly (truncation / resolver gap, B-082);
             * N is unknown so END cannot be located — stop cleanly (SV-MD). */
            r.body_off = body_off;
            r.body_len = o.end >= body_off ? o.end - body_off : 0;
            r.record_off = rec_off;
            r.record_len = len - rec_off;
            if ((rc = md_push(md, &r)) != ARC_FMT_OK) { break; }
            rc = arc_obj_outcome_code(o.outcome);
            break;
        }
        size_t body_len = o.end - body_off;   /* bytes consumed after version   */
        r.body_off = body_off;
        r.body_len = body_len;
        size_t end_off = body_off + body_len;
        if (len - end_off < 4) { rc = ARC_FMT_ETRUNC; break; }
        uint32_t end = arc_rd_u32(md->copy + end_off);
        if (end != ARC_SAVE_MD_END) { rc = ARC_FMT_ECODEC; break; }  /* bad END */
        r.record_off = rec_off;
        r.record_len = (end_off + 4) - rec_off;
        if ((rc = md_push(md, &r)) != ARC_FMT_OK) { break; }
        pos = end_off + 4;
    }
    md->consumed = pos;
    md->ok = (rc == ARC_FMT_OK && pos == len);
    return rc == ARC_FMT_OK ? (md->ok ? ARC_FMT_OK : ARC_FMT_ECODEC) : rc;
}

void arc_save_md_free(arc_save_md *md)
{
    if (!md) { return; }
    free(md->rec); free(md->copy); free(md);
}

size_t arc_save_md_count(const arc_save_md *md) { return md ? md->n : 0; }
int    arc_save_md_ok(const arc_save_md *md)    { return md && md->ok; }
size_t arc_save_md_consumed(const arc_save_md *md) { return md ? md->consumed : 0; }

int arc_save_md_record_at(const arc_save_md *md, size_t i, arc_save_md_record *rec)
{
    if (!md || !rec || i >= md->n) { return ARC_FMT_ERANGE; }
    *rec = md->rec[i];
    return ARC_FMT_OK;
}

const uint8_t *arc_save_md_bytes(const arc_save_md *md, size_t *len_out)
{
    if (len_out) { *len_out = md ? md->len : 0; }
    return md ? md->copy : NULL;
}

/* ======================================================================== *
 * §6.3 `mobile.mdy`
 * ======================================================================== */

struct arc_save_mdy {
    uint8_t              *copy;
    size_t                len;
    arc_pro_wire_resolver resolver;
    void                 *user;
    size_t               *rec_off;     /* start offset of each mob record        */
    size_t                n, cap;
    size_t                skipped;     /* 0xFFFFFFFF dwords skipped              */
    size_t                tail_off, tail_len;
    int                   mid_record;  /* stopped INSIDE a record body (ARC-33)  */
    int                   tail_cls;    /* arc_save_mdy_tail_class (ARC-33)       */
};

static int mdy_push(arc_save_mdy *m, size_t off)
{
    if (m->n == m->cap) {
        size_t nc = m->cap ? m->cap * 2 : 8;
        size_t *p = realloc(m->rec_off, nc * sizeof *p);
        if (!p) { return ARC_FMT_ENOMEM; }
        m->rec_off = p; m->cap = nc;
    }
    m->rec_off[m->n++] = off;
    return ARC_FMT_OK;
}

int arc_save_mdy_parse(const uint8_t *buf, size_t len,
                       arc_pro_wire_resolver resolver, void *user,
                       arc_save_mdy **out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    arc_save_mdy *m = calloc(1, sizeof *m);
    if (!m) { return ARC_FMT_ENOMEM; }
    m->copy = malloc(len ? len : 1);
    if (!m->copy) { free(m); return ARC_FMT_ENOMEM; }
    if (len) { memcpy(m->copy, buf, len); }
    m->len = len;
    m->resolver = resolver; m->user = user;
    *out = m;

    static const uint32_t accept[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
    int rc = ARC_FMT_OK;
    size_t pos = 0;
    while (pos < len) {
        /* Skip a separator dword (§6.3). */
        if (len - pos >= 4 && arc_rd_u32(m->copy + pos) == ARC_SAVE_MDY_SKIP) {
            m->skipped++; pos += 4; continue;
        }
        /* A contiguous mob record begins with an accepted version word + a
         * plausible objectType — otherwise this is the V2/unknown tail (§6.3). */
        if (!arc_obj_looks_like_header(m->copy, len, pos)) { break; }
        arc_obj o;
        arc_obj_parse(m->copy, len, pos, accept, 2, resolver, user, &o);
        if (o.outcome != ARC_PRO_OK) {
            /* Header looked right but the body did not fully decode (resolver
             * gap B-082 / truncation): treat the rest as opaque tail rather than
             * guessing. The leading records parsed are still valid. ARC-33: the
             * stop is INSIDE a record whose header matched — the tail is parse
             * residue (proven truncation/undecodable body), never a party
             * signal, even though it is non-empty. */
            m->mid_record = 1;
            break;
        }
        if ((rc = mdy_push(m, pos)) != ARC_FMT_OK) { break; }
        pos = o.end;
    }
    if (rc == ARC_FMT_OK && pos < len) {
        m->tail_off = pos;
        m->tail_len = len - pos;
        /* ARC-33 fail-closed classification: residue = mid-record break, or a
         * boundary remainder too short for the documented 12-byte V2 magic
         * (fmt-save.md §6.3) — neither can be a V2 character record. Only a
         * >= 12 B boundary block that no mob header starts is V2-CONSISTENT
         * (UNKNOWN); with the magic value unknown (B-070) that is still not a
         * proof, but it is the structural signature of one. */
        m->tail_cls = (m->mid_record || m->tail_len < 12)
                          ? (int)ARC_SAVE_MDY_TAIL_RESIDUE
                          : (int)ARC_SAVE_MDY_TAIL_UNKNOWN;
        rc = ARC_FMT_ECODEC;   /* "parsed what we can, rest kept verbatim" */
    }
    return rc;
}

void arc_save_mdy_free(arc_save_mdy *m)
{
    if (!m) { return; }
    free(m->rec_off); free(m->copy); free(m);
}

size_t arc_save_mdy_count(const arc_save_mdy *m)   { return m ? m->n : 0; }
size_t arc_save_mdy_skipped(const arc_save_mdy *m) { return m ? m->skipped : 0; }

int arc_save_mdy_object_at(const arc_save_mdy *m, size_t i, arc_obj *obj)
{
    if (!m || !obj || i >= m->n) { return ARC_FMT_ERANGE; }
    static const uint32_t accept[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
    return arc_obj_parse(m->copy, m->len, m->rec_off[i], accept, 2,
                         m->resolver, m->user, obj);
}

const uint8_t *arc_save_mdy_tail(const arc_save_mdy *m, size_t *len_out)
{
    if (len_out) { *len_out = m ? m->tail_len : 0; }
    return (m && m->tail_len) ? m->copy + m->tail_off : NULL;
}

arc_save_mdy_tail_class arc_save_mdy_tail_kind(const arc_save_mdy *m)
{
    if (!m || m->tail_len == 0) { return ARC_SAVE_MDY_TAIL_NONE; }
    return (arc_save_mdy_tail_class)m->tail_cls;
}

const uint8_t *arc_save_mdy_bytes(const arc_save_mdy *m, size_t *len_out)
{
    if (len_out) { *len_out = m ? m->len : 0; }
    return m ? m->copy : NULL;
}

/* ======================================================================== *
 * §7 global tables
 * ======================================================================== */

int arc_datasav_open(const uint8_t *buf, size_t len, arc_datasav *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    if (len < ARC_DATASAV_HEADER_MIN) { return ARC_FMT_ETRUNC; }
    out->base = buf;
    out->len = len;
    out->header0 = arc_rd_i32(buf + 0);
    out->header1 = arc_rd_i32(buf + 4);
    size_t body = len - ARC_DATASAV_HEADER_MIN;
    out->row_count = body / 16;
    out->trailing = body % 16;
    return ARC_FMT_OK;
}

int arc_datasav_row(const arc_datasav *d, size_t i, int32_t lane[4])
{
    if (!d || !lane || i >= d->row_count) { return ARC_FMT_ERANGE; }
    const uint8_t *p = d->base + ARC_DATASAV_HEADER_MIN + i * 16;
    lane[0] = arc_rd_i32(p + 0);
    lane[1] = arc_rd_i32(p + 4);
    lane[2] = arc_rd_i32(p + 8);
    lane[3] = arc_rd_i32(p + 12);
    return ARC_FMT_OK;
}

int arc_data2_open(const uint8_t *buf, size_t len, arc_data2 *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    out->base = buf;
    out->len = len;
    out->pair_count = len / 8;
    out->trailing = len % 8;
    /* §7.2 requires ≥32 whole pairs. */
    if (out->pair_count < ARC_DATA2_MIN_PAIRS) { return ARC_FMT_ETRUNC; }
    return ARC_FMT_OK;
}

int arc_data2_pair_at(const arc_data2 *d, size_t i, arc_data2_pair *p)
{
    if (!d || !p || i >= d->pair_count) { return ARC_FMT_ERANGE; }
    const uint8_t *q = d->base + i * 8;
    p->state = arc_rd_i32(q + 0);
    p->id    = arc_rd_i32(q + 4);
    return ARC_FMT_OK;
}

/* ======================================================================== *
 * §11 coop.sav
 * ======================================================================== */

int arc_coop_sav_parse(const uint8_t *buf, size_t len, arc_coop_sav *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    if (len < ARC_COOP_SAV_SIZE) { return ARC_FMT_ETRUNC; }
    out->magic = arc_rd_u32(buf + 0);
    if (out->magic != ARC_COOP_SAV_MAGIC) { return ARC_FMT_EMAGIC; }
    out->version = arc_rd_u32(buf + 4);
    out->coop_enabled  = buf[8];
    out->p2_slot_index = buf[9];
    out->reserved[0]   = buf[10];
    out->reserved[1]   = buf[11];
    return ARC_FMT_OK;
}
