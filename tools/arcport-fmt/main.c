/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arcport-fmt: inspect ART/MES/PRO/SEC/MOB/terrain/SCR files through the VFS and
 * run aggregate censuses over a whole install (B-054 / B-061 / B-062).
 *
 *   arcport-fmt info|dump art|mes|pro|sec|mob|terrain|scr <install_dir> <vfs_path>
 *   arcport-fmt census sec|mob|map <install_dir>
 *   arcport-fmt census scr|dlg|save <install_dir>
 *   arcport-fmt census art|mes|pro|all <install_dir> [--all-layers] [--probe]
 *   arcport-fmt census probe|probe-art|probe-mes|probe-pro <install_dir> [--all-layers]
 *
 * `info`/`dump` print aggregate/structural facts for one file (the SA-0x §9/§10/
 * §11/§14 style checks); `dump` is the verbose per-record view for manual
 * inspection by the spec team. `census` walks every reachable .sec / .mob / map /
 * .scr / .dlg file via the VFS and prints AGGREGATE STATS ONLY (counts,
 * size/field histograms, bit popcounts, distinct-tuple counts, failure counts by
 * error code) covering SA-05 §11, SA-10 §9 and SA-06 §14, plus one line per spike
 * (MS-* / TM-*) with which form was seen how often. It NEVER prints bytes, tile
 * values, text, names, script bytes or object/operand field values (LEGAL §3/§6).
 *
 * This tool is the only place the readers meet the VFS: the src/fmt and
 * src/script libraries are pure (const uint8_t*, size_t) and never link the VFS.
 * No game data lives on this box; the tool is for later runs on the user's own
 * install. */
#include "census.h"
#include "mapload.h"
#include "render.h"
#include "tilebits.h"
#include "objart.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/art.h"
#include "fmt/mes.h"
#include "fmt/pro.h"
#include "fmt/mob.h"
#include "fmt/sec.h"
#include "fmt/terrain.h"
#include "fmt/object.h"
#include "fmt/scrlink.h"
#include "fmt/objfail.h"
#include "fmt/mapkey.h"
#include "fmt/save.h"
#include "fmt/bik.h"
#include "fmt/fmt.h"
#include "map/maploader.h"
#include "core/artcache.h"
#include "script/scr.h"
#include "script/vm.h"
#include "script/dlg.h"
#include "script/scrvfs.h"
#include "vfs/vfs.h"

static int usage(void)
{
    fprintf(stderr,
        "usage: arcport-fmt info|dump art|mes|pro|sec|mob|terrain|scr|bik <install_dir> <vfs_path>\n"
        "       arcport-fmt render <install_dir> --map-index N [--center tx,ty] [--size WxH] [--objects] [--out file.png]\n"
        "       arcport-fmt census render <install_dir> [--objects]\n"
        "       arcport-fmt census sec|mob|map <install_dir>\n"
        "       arcport-fmt census scr|dlg|save <install_dir>\n"
        "       arcport-fmt census scrvfs <install_dir>\n"
        "       arcport-fmt census probe-scrlink <install_dir>\n"
        "       arcport-fmt census probe-objfail <install_dir>\n"
        "       arcport-fmt census mapload <install_dir>\n"
        "       arcport-fmt census tilebits <install_dir>\n"
        "       arcport-fmt census objart <install_dir>\n"
        "       arcport-fmt census art|mes|pro|all <install_dir> [--all-layers] [--probe]\n"
        "       arcport-fmt census probe|probe-art|probe-mes|probe-pro <install_dir> [--all-layers]\n");
    return 2;
}

/* Read a VFS path into a freshly malloc'd buffer (caller frees). */
static uint8_t *slurp(const char *dir, const char *path, size_t *len)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
    if (!v) {
        if (strcmp(err, "install dir not found") == 0) {
            fprintf(stderr, "arcport-fmt: invalid install directory\n");
        } else {
            fprintf(stderr, "arcport-fmt: install could not be indexed\n");
        }
        return NULL;
    }
    void *buf = arc_vfs_read(v, path, len, err, sizeof err);
    if (!buf) { fprintf(stderr, "arcport-fmt: failed to read file: %s\n", err); }
    arc_vfs_close(v);
    return buf;
}

/* ------------------------------------------------------------------- ART --- */
static int do_art(const uint8_t *buf, size_t len, int dump)
{
    arc_art a;
    int rc = arc_art_open(buf, len, &a);
    if (rc != ARC_FMT_OK) { fprintf(stderr, "art: %s\n", arc_fmt_strerror(rc)); return 1; }

    printf("art: flags=0x%x frameRate=%u rotations=%u frameCount=%u frames=%u palettes=%u\n",
           a.hdr.flags, a.hdr.frame_rate, a.hdr.rotations, a.hdr.frame_count,
           a.hdr.frames, a.hdr.palette_count);
    printf("art: rotationCountField=%u (expect 8)\n", a.hdr.rotation_count);

    uint32_t wmin = 0xFFFFFFFFu, wmax = 0, hmin = 0xFFFFFFFFu, hmax = 0;
    size_t raw = 0, rle = 0, decode_fail = 0, unchecked = 0;
    for (uint32_t i = 0; i < a.hdr.frames; i++) {
        arc_art_frame f;
        if (arc_art_frame_header(&a, i, &f) != ARC_FMT_OK) { decode_fail++; continue; }
        if (f.width  < wmin) { wmin = f.width;  } if (f.width  > wmax) { wmax = f.width;  }
        if (f.height < hmin) { hmin = f.height; } if (f.height > hmax) { hmax = f.height; }
        unsigned long long px = (unsigned long long)f.width * f.height;
        if (f.data_size == px) { raw++; } else if (f.data_size < px) { rle++; }
        if (dump) {
            printf("  frame %u: %ux%u dataSize=%u center=(%d,%d) delta=(%d,%d)\n",
                   i, f.width, f.height, f.data_size, f.center_x, f.center_y, f.delta_x, f.delta_y);
        }
        if (px == 0) {
            if (f.data_size != 0) { decode_fail++; }
        } else if (px > 64u * 1024 * 1024) {
            unchecked++;
        } else {
            uint8_t *tmp = malloc((size_t)px);
            if (!tmp) {
                unchecked++;
            } else {
                if (arc_art_decode_frame(&a, i, tmp, (size_t)px) != ARC_FMT_OK) { decode_fail++; }
                free(tmp);
            }
        }
    }
    if (a.hdr.frames) {
        printf("art: frame dims w[%u..%u] h[%u..%u]; codec raw=%zu rle=%zu; decode_fail=%zu unchecked=%zu\n",
               wmin, wmax, hmin, hmax, raw, rle, decode_fail, unchecked);
    }
    printf("art: trailing_bytes=%zu (expect 0)\n", a.trailing);
    return (decode_fail || unchecked || a.trailing) ? 1 : 0;
}

/* ------------------------------------------------------------------- MES --- */
static int do_mes(const uint8_t *buf, size_t len, int dump)
{
    int err = 0;
    arc_mes *m = arc_mes_parse(buf, len, &err);
    if (!m) { fprintf(stderr, "mes: %s\n", arc_fmt_strerror(err)); return 1; }

    size_t n = arc_mes_count(m), with_sound = 0, dups = 0;
    for (size_t i = 0; i < n; i++) {
        const arc_mes_entry *e = arc_mes_at(m, i);
        if (e->sound) { with_sound++; }
        if (arc_mes_lookup(m, e->index)->order != e->order) { dups++; }
        if (dump) {
            printf("  [%zu] index=%d sound_len=%zu text_len=%zu\n",
                   e->order, e->index, e->sound_len, e->text_len);
        }
    }
    printf("mes: entries=%zu with_sound=%zu duplicate_occurrences=%zu index_bytes=%zu\n",
           n, with_sound, dups, arc_mes_index_bytes(m));
    arc_mes_free(m);
    return 0;
}

/* ------------------------------------------------------------ object codec --- */
static const char *wt_name(arc_pro_wire_type w)
{
    static const char *n[] = { "unknown", "i32", "f32", "rgb24", "objectid",
        "i64", "string", "i32[]", "u32[]", "i64[]", "handle[]", "script[]", "quest[]", "handle" };
    return (w >= 0 && (size_t)w < sizeof n / sizeof *n) ? n[w] : "?";
}

static const char *outcome_name(arc_pro_outcome o)
{
    switch (o) {
    case ARC_PRO_OK:          return "ok (fully consumed)";
    case ARC_PRO_TRAILING:    return "trailing bytes";
    case ARC_PRO_UNKNOWN_BIT: return "unknown-bit stop";
    case ARC_PRO_TRUNCATED:   return "truncated";
    case ARC_PRO_INVALID:     return "invalid length";
    case ARC_PRO_BAD_HEADER:  return "bad header";
    default:                  return "?";
    }
}

static int do_pro(const uint8_t *buf, size_t len, int dump)
{
    arc_pro *p = NULL;
    int rc = arc_pro_parse(buf, len, NULL, NULL, &p);
    if (!p) { fprintf(stderr, "pro: %s\n", arc_fmt_strerror(rc)); return 1; }

    printf("pro: version=0x%08x objectType=%u prototype=%d bitmap=%u props=%zu\n",
           (unsigned)arc_pro_version(p), arc_pro_object_type(p),
           arc_pro_is_prototype(p), arc_pro_bitmap_len(p), arc_pro_prop_count(p));
    printf("pro: outcome=%s consumed=%zu/%zu",
           outcome_name(arc_pro_result(p)), arc_pro_consumed(p), arc_pro_total(p));
    if (arc_pro_result(p) == ARC_PRO_UNKNOWN_BIT) {
        printf(" stopped_bit=%u (objectType %u) <- candidate table gap (P1)",
               arc_pro_stopped_bit(p), arc_pro_object_type(p));
    }
    printf("\n");
    if (dump) {
        for (size_t i = 0; i < arc_pro_prop_count(p); i++) {
            const arc_pro_prop *pr = arc_pro_prop_at(p, i);
            printf("  bit %u: %-8s off=%zu len=%zu present=%d\n",
                   pr->bit, wt_name(pr->type), pr->off, pr->len, pr->present);
        }
    }
    arc_pro_outcome o = arc_pro_result(p);
    arc_pro_free(p);
    return o == ARC_PRO_OK ? 0 : 1;
}

static void print_obj(const arc_obj *o, int dump)
{
    printf("  object: version=0x%08x objectType=%u prototype=%d propCollection=%d outcome=%s\n",
           (unsigned)o->version, o->object_type, o->is_prototype,
           o->is_prototype ? 0 : o->prop_collection_items, outcome_name(o->outcome));
    if (dump) {
        for (size_t i = 0; i < o->prop_count; i++) {
            printf("    bit %u: %-8s len=%zu present=%d\n",
                   o->props[i].bit, wt_name(o->props[i].type), o->props[i].len, o->props[i].present);
        }
    }
}

/* ------------------------------------------------------------------- MOB --- */
static int do_mob(const uint8_t *buf, size_t len, int dump)
{
    arc_mob *m = NULL;
    int rc = arc_mob_parse(buf, len, NULL, NULL, &m);
    if (!m) { fprintf(stderr, "mob: %s\n", arc_fmt_strerror(rc)); return 1; }
    const arc_obj *o = arc_mob_object(m);
    printf("mob: ok=%d trailing=%zu\n", arc_mob_ok(m), arc_mob_trailing(m));
    print_obj(o, dump);
    int ret = arc_mob_ok(m) ? 0 : 1;
    arc_mob_free(m);
    return ret;
}

/* ------------------------------------------------------------------- SEC --- */
static int do_sec(const uint8_t *buf, size_t len, int dump)
{
    arc_sec *s = NULL;
    int rc = arc_sec_parse(buf, len, NULL, NULL, &s);
    if (!s) { fprintf(stderr, "sec: %s\n", arc_fmt_strerror(rc)); return 1; }

    const char *res = arc_sec_result(s) == ARC_SEC_OK ? "ok"
                    : arc_sec_result(s) == ARC_SEC_BAD_VERSION ? "bad-version" : "truncated";
    printf("sec: result=%s version=0x%08x lights=%u roofs=%d blockmask=%d\n",
           res, (unsigned)arc_sec_version(s), arc_sec_light_count(s),
           arc_sec_has_roofs(s), arc_sec_has_blockmask(s));
    printf("sec: tileScripts=%d sectorScript=%d block0003=%d\n",
           arc_sec_tile_script_count(s), arc_sec_has_sector_script(s), arc_sec_has_block0003(s));
    printf("sec: objects declared=%d discovered=%zu accounting_ok=%d resync=%zu gap_bytes=%zu unknown_bit=%zu\n",
           arc_sec_declared_object_count(s), arc_sec_object_count(s), arc_sec_accounting_ok(s),
           arc_sec_resync_count(s), arc_sec_gap_bytes(s), arc_sec_unknown_bit_stops(s));
    if (arc_sec_has_blockmask(s)) {
        size_t blocked = 0;
        for (unsigned ty = 0; ty < ARC_SEC_SIDE; ty++) {
            for (unsigned tx = 0; tx < ARC_SEC_SIDE; tx++) { blocked += (size_t)arc_sec_blocked(s, tx, ty); }
        }
        printf("sec: blocked_tiles=%zu/%u\n", blocked, ARC_SEC_TILES);
    }
    if (dump) {
        for (size_t i = 0; i < arc_sec_object_count(s); i++) {
            arc_obj o;
            if (arc_sec_object_at(s, i, &o) == ARC_FMT_OK) { print_obj(&o, 0); }
        }
    }
    int ret = arc_sec_result(s) == ARC_SEC_OK ? 0 : 1;
    arc_sec_free(s);
    return ret;
}

/* --------------------------------------------------------------- terrain --- */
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

static int do_terrain(const uint8_t *buf, size_t len, const char *path, int dump)
{
    (void)dump;
    if (ends_ci(path, ".prp")) {
        arc_map_prp p;
        if (arc_map_prp_parse(buf, len, &p) != ARC_FMT_OK) { fprintf(stderr, "prp: parse failed\n"); return 1; }
        printf("prp: baseTerrain=%u limitX=%llu limitY=%llu sectors=%ux%u\n",
               p.base_terrain_type, (unsigned long long)p.limit_x, (unsigned long long)p.limit_y,
               arc_sector_span(p.limit_x), arc_sector_span(p.limit_y));
        return 0;
    }
    if (ends_ci(path, ".tdf")) {
        arc_tdf t;
        int rc = arc_tdf_parse(buf, len, &t);
        const char *form = t.form == ARC_TDF_VLEON1 ? "vleon1" : t.form == ARC_TDF_ARCNET ? "arcnet" : "unknown";
        printf("tdf: form=%s mode=%d flags=0x%x cols=%llu rows=%llu baseTerrain=%u grid_raw=%d\n",
               form, (int)t.mode, t.flags, (unsigned long long)t.cols, (unsigned long long)t.rows,
               t.base_terrain_type, t.grid_raw);
        return rc == ARC_FMT_OK ? 0 : 1;
    }
    if (ends_ci(path, ".sbf")) {
        arc_map_sbf s;
        if (arc_map_sbf_parse(buf, len, &s) != ARC_FMT_OK) { fprintf(stderr, "sbf: parse failed\n"); return 1; }
        printf("sbf: blocked_sectors=%u\n", s.count);
        return 0;
    }
    if (ends_ci(path, ".jmp")) {
        arc_map_jmp_info j;
        if (arc_map_jmp_probe(buf, len, &j) != ARC_FMT_OK) { fprintf(stderr, "jmp: too short\n"); return 1; }
        printf("jmp: count=%u record_size=%zu known=%d settled32=%d (size B-061; fields TM-JMP)\n",
               j.count, j.record_size, j.record_size_known, j.record_size_is_settled);
        return 0;
    }
    fprintf(stderr, "terrain: unrecognised extension (expect .prp/.tdf/.sbf/.jmp)\n");
    return 1;
}

/* ============================== census ==================================== */
/* A census walks the VFS with a glob and accumulates aggregates via a callback.
 * Nothing but counts/histograms is ever printed (LEGAL §3). */

typedef struct { arc_vfs *v; void *acc; } census_ctx;

static const char *basename_bs(const char *p)
{
    const char *b = p;
    for (const char *c = p; *c; c++) { if (*c == '\\' || *c == '/') { b = c + 1; } }
    return b;
}

/* Shared object-header census counters (SA-05 §11 check 8 / SA-04 §9). */
#define OBJ_GAP_CAP 256   /* distinct (objectType,bit) first-stop pairs tracked */
typedef struct {
    size_t ver08, ver77, ver_other;
    size_t type[18], type_bad;
    size_t instances, prototypes, prop_collection_present;
    size_t out_ok, out_trailing, out_unknown, out_truncated, out_invalid, out_badhdr;
    size_t unknown_bit_pairs;   /* total (type,bit) unknown-bit stops seen */
    /* The DISTINCT (objectType,bit) first-stop gap set (P1 resolver gaps): the
     * value needed to re-measure MS-0003SIZE / MS-OBJPAD / MS-LIGHT-EXT once
     * 0x77 objects parse (B-075). Fixed array; overflow is counted, not stored. */
    struct { uint32_t type, bit; size_t count; } gap[OBJ_GAP_CAP];
    size_t n_gap, gap_overflow;
} obj_census;

static void obj_census_gap(obj_census *oc, uint32_t type, uint32_t bit)
{
    for (size_t i = 0; i < oc->n_gap; i++) {
        if (oc->gap[i].type == type && oc->gap[i].bit == bit) { oc->gap[i].count++; return; }
    }
    if (oc->n_gap < OBJ_GAP_CAP) {
        oc->gap[oc->n_gap].type = type; oc->gap[oc->n_gap].bit = bit;
        oc->gap[oc->n_gap].count = 1; oc->n_gap++;
    } else { oc->gap_overflow++; }
}

static void obj_census_add(obj_census *oc, const arc_obj *o)
{
    if (o->version == 0x00000008) { oc->ver08++; }
    else if (o->version == 0x00000077) { oc->ver77++; }
    else { oc->ver_other++; }
    if (o->object_type < 18) { oc->type[o->object_type]++; } else { oc->type_bad++; }
    if (o->is_prototype) { oc->prototypes++; } else { oc->instances++; oc->prop_collection_present++; }
    switch (o->outcome) {
    case ARC_PRO_OK:          oc->out_ok++; break;
    case ARC_PRO_TRAILING:    oc->out_trailing++; break;
    case ARC_PRO_UNKNOWN_BIT: oc->out_unknown++; oc->unknown_bit_pairs++;
                              obj_census_gap(oc, o->object_type, o->stopped_bit); break;
    case ARC_PRO_TRUNCATED:   oc->out_truncated++; break;
    case ARC_PRO_INVALID:     oc->out_invalid++; break;
    case ARC_PRO_BAD_HEADER:  oc->out_badhdr++; break;
    default: break;
    }
}

static void obj_census_print(const char *tag, const obj_census *oc)
{
    printf("%s: header version08=%zu ver77=%zu other=%zu ; instances=%zu prototypes=%zu propCollection=%zu\n",
           tag, oc->ver08, oc->ver77, oc->ver_other, oc->instances, oc->prototypes, oc->prop_collection_present);
    printf("%s: objectType", tag);
    for (int t = 0; t < 18; t++) { printf(" %d=%zu", t, oc->type[t]); }
    printf(" bad=%zu\n", oc->type_bad);
    printf("%s: outcome ok=%zu trailing=%zu unknown_bit=%zu truncated=%zu invalid=%zu bad_header=%zu\n",
           tag, oc->out_ok, oc->out_trailing, oc->out_unknown, oc->out_truncated, oc->out_invalid, oc->out_badhdr);
    /* The (objectType,bit) first-stop gap SET (distinct pairs + per-pair count),
     * the P1 resolver gaps that drive the re-measurement (B-075). */
    printf("%s: unknown-bit stops=%zu distinct_gaps=%zu set={", tag, oc->unknown_bit_pairs, oc->n_gap);
    for (size_t i = 0; i < oc->n_gap; i++) {
        printf("%s(%u,%u):%zu", i ? "," : "", oc->gap[i].type, oc->gap[i].bit, oc->gap[i].count);
    }
    printf("} overflow=%zu\n", oc->gap_overflow);
}

/* ---- census sec ---- */
typedef struct {
    size_t files, fail_etrunc, fail_emagic, fail_other;
    size_t ver[5], ver_bad;
    size_t lights_total, lights_min, lights_max, sectors_with_lights;
    size_t light_accounting_bad;  /* sectors with validated lights AND !accounting_ok (MS-LIGHT-EXT) */
    size_t lightflag[5];      /* OFF,DARK,ANIM,INDOOR,OUTDOOR popcount */
    size_t tilebit[32];
    size_t tile_sectors;      /* sectors whose tile block was validated (MS-TILEBITS source) */
    size_t roofed, unroofed;
    size_t blockmask_sectors, blocked_tiles_total;
    long long declared_total, discovered_total;
    size_t accounting_ok, accounting_bad;
    size_t resync_sectors, gap_bytes_total;
    size_t failed_objects_total;
    /* MS-KEY (SA-05 §11.9): filename decimal key shape + decoded-coord sanity.
     * The unpack masks X to 26 bits, so a width check on the DECODED X is always
     * true (every value fits by construction) — instead we report the original
     * key's 32-/64-bit shape and whether the decoded (sx,sy) fall within the
     * CONTAINING MAP'S sector grid (cols=ceil(limit_x/64), rows=ceil(limit_y/64)
     * from the sibling map.prp, SA-10 §4.2). When the map's map.prp is missing or
     * unparseable the bounds are unknown and counted separately (key_bounds_unavail)
     * rather than being scored against an arbitrary fixed cap. */
    size_t key_numeric, key_nonnumeric;
    size_t key_shape32, key_shape64;
    size_t key_coords_ok, key_coords_bad, key_bounds_unavail;
    uint32_t key_max_sx, key_max_sy;
    /* One-entry cache of the last map dir's grid bounds (sectors are enumerated
     * per-map, so this avoids re-reading map.prp for every sibling .sec). */
    char     bounds_dir[512];
    int      bounds_known, bounds_avail;
    uint32_t bounds_cols, bounds_rows;
    size_t basic_plus, basic_plus_ok;
    obj_census oc;
    int first;
} sec_census;

/* Resolve the containing map's sector grid for a .sec at `path` by reading its
 * sibling "<map_dir>\map.prp" through the VFS (SA-10 §2/§4.2). Caches the last
 * map dir so a whole map's sectors share one probe. Returns 1 with cols/rows
 * set when the bounds are known, 0 when map.prp is missing/unparseable. */
static int sec_grid_bounds(sec_census *c, arc_vfs *v, const char *path,
                           uint32_t *cols, uint32_t *rows)
{
    const char *b = basename_bs(path);
    size_t dlen = (size_t)(b - path);           /* dir prefix incl. trailing sep */
    char prp[512];
    if (dlen + sizeof "map.prp" > sizeof prp) { return 0; }   /* too long to build */
    memcpy(prp, path, dlen);
    memcpy(prp + dlen, "map.prp", sizeof "map.prp");

    if (!c->bounds_known || strcmp(prp, c->bounds_dir) != 0) {
        c->bounds_known = 1;
        c->bounds_avail = 0;
        snprintf(c->bounds_dir, sizeof c->bounds_dir, "%s", prp);
        char err[256]; size_t len = 0;
        uint8_t *buf = arc_vfs_read(v, prp, &len, err, sizeof err);
        if (buf) {
            arc_map_prp p;
            if (arc_map_prp_parse(buf, len, &p) == ARC_FMT_OK && p.limit_x && p.limit_y) {
                c->bounds_avail = 1;
                c->bounds_cols = arc_sector_span(p.limit_x);
                c->bounds_rows = arc_sector_span(p.limit_y);
            }
            free(buf);
        }
    }
    if (!c->bounds_avail) { return 0; }
    *cols = c->bounds_cols; *rows = c->bounds_rows;
    return 1;
}

static int cb_sec(const char *path, void *user)
{
    census_ctx *cx = user;
    sec_census *c = cx->acc;
    char err[256]; size_t len = 0;
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    c->files++;

    /* MS-KEY (SA-05 §11.9): the filename is a decimal sector key. Report its
     * 32-/64-bit shape (does the original value need more than 32 bits?) and
     * whether the decoded (sx,sy) fall inside the CONTAINING MAP'S sector grid
     * (read from the sibling map.prp) — NOT a width check on the already-masked X
     * (which is vacuously true), and not an arbitrary fixed cap. */
    {
        const char *b = basename_bs(path);
        char *end = NULL;
        unsigned long long k = strtoull(b, &end, 10);
        if (end != b && end && (*end == '.' )) {
            c->key_numeric++;
            if (k > 0xFFFFFFFFull) { c->key_shape64++; } else { c->key_shape32++; }
            uint32_t sx, sy; arc_sector_key_unpack((uint64_t)k, &sx, &sy);
            uint32_t cols, rows;
            if (sec_grid_bounds(c, cx->v, path, &cols, &rows)) {
                if (sx < cols && sy < rows) { c->key_coords_ok++; }
                else { c->key_coords_bad++; }
            } else { c->key_bounds_unavail++; }
            if (sx > c->key_max_sx) { c->key_max_sx = sx; }
            if (sy > c->key_max_sy) { c->key_max_sy = sy; }
        } else { c->key_nonnumeric++; }
    }

    arc_sec *s = NULL;
    arc_sec_parse(buf, len, NULL, NULL, &s);
    if (!s) { free(buf); return 0; }
    arc_sec_outcome r = arc_sec_result(s);
    if (r != ARC_SEC_OK) {
        if (r == ARC_SEC_TRUNCATED) { c->fail_etrunc++; }
        else if (r == ARC_SEC_BAD_VERSION) { c->fail_emagic++; }
        else { c->fail_other++; }
    }
    int32_t v = arc_sec_version(s);
    if (v >= ARC_SEC_VER_NO_INFO && v <= ARC_SEC_VER_FULL) { c->ver[v - ARC_SEC_VER_NO_INFO]++; }
    else { c->ver_bad++; }
    if (v >= ARC_SEC_VER_BASIC) { c->basic_plus++; if (arc_sec_accounting_ok(s)) { c->basic_plus_ok++; } }

    /* Lights (SA-05 §3.1). A truncated light block leaves arc_sec_light_count
     * holding an UNVALIDATED declared count (e.g. 0xFFFFFFFF from a four-byte
     * 0xFFFFFFFF file); iterating it blindly would fire ~4.29e9 dead accessor
     * calls (Codex r3 finding 1). Bound the walk to records the reader can
     * actually return by stopping at the first accessor failure, and aggregate
     * only those validated lights. */
    uint32_t lc = arc_sec_light_count(s);
    size_t lights_ok = 0;
    for (uint32_t i = 0; i < lc; i++) {
        arc_sec_light li;
        if (arc_sec_light_at(s, i, &li) != ARC_FMT_OK) { break; }
        lights_ok++;
        if (li.flags & ARC_SEC_LF_OFF)       { c->lightflag[0]++; }
        if (li.flags & ARC_SEC_LF_DARK)      { c->lightflag[1]++; }
        if (li.flags & ARC_SEC_LF_ANIMATING) { c->lightflag[2]++; }
        if (li.flags & ARC_SEC_LF_INDOOR)    { c->lightflag[3]++; }
        if (li.flags & ARC_SEC_LF_OUTDOOR)   { c->lightflag[4]++; }
    }
    c->lights_total += lights_ok;
    if (lights_ok) {
        c->sectors_with_lights++;
        if (!c->first || lights_ok < c->lights_min) { c->lights_min = lights_ok; }
        if (lights_ok > c->lights_max) { c->lights_max = lights_ok; }
        c->first = 1;
        /* MS-LIGHT-EXT (finding 2): this sector carries decoded lights AND its
         * whole-file accounting did not close — an extended-light-variant
         * candidate. Tracked PER SECTOR so a malformed UNLIT sector's accounting
         * failure is never attributed to the lit sectors. */
        if (!arc_sec_accounting_ok(s)) { c->light_accounting_bad++; }
    }
    /* MS-TILEBITS: per-bit popcount across the 4096 tile words (aggregate).
     * Skip sectors that stopped before the tile block (arc_sec_has_tiles == 0):
     * their bytes are not tiles and would otherwise pollute every bit counter. */
    if (arc_sec_has_tiles(s)) {
        c->tile_sectors++;
        for (unsigned ty = 0; ty < ARC_SEC_SIDE; ty++) {
            for (unsigned tx = 0; tx < ARC_SEC_SIDE; tx++) {
                uint32_t t = arc_sec_tile(s, tx, ty);
                for (int bit = 0; bit < 32; bit++) { if (t & (1u << bit)) { c->tilebit[bit]++; } }
            }
        }
    }
    if (arc_sec_has_roofs(s)) { c->roofed++; } else { c->unroofed++; }
    if (arc_sec_has_blockmask(s)) {
        c->blockmask_sectors++;
        for (unsigned ty = 0; ty < ARC_SEC_SIDE; ty++) {
            for (unsigned tx = 0; tx < ARC_SEC_SIDE; tx++) { c->blocked_tiles_total += (size_t)arc_sec_blocked(s, tx, ty); }
        }
    }
    c->declared_total += arc_sec_declared_object_count(s);
    c->discovered_total += (long long)arc_sec_object_count(s);
    if (arc_sec_accounting_ok(s)) { c->accounting_ok++; } else { c->accounting_bad++; }
    if (arc_sec_resync_count(s)) { c->resync_sectors++; }
    c->gap_bytes_total += arc_sec_gap_bytes(s);
    c->failed_objects_total += arc_sec_failed_object_count(s);

    for (size_t i = 0; i < arc_sec_object_count(s); i++) {
        arc_obj o;
        arc_sec_object_at(s, i, &o);
        obj_census_add(&c->oc, &o);
    }
    arc_sec_free(s);
    free(buf);
    return 0;
}

static int census_sec(arc_vfs *v)
{
    sec_census c; memset(&c, 0, sizeof c);
    census_ctx cx = { v, &c };
    arc_vfs_enumerate(v, "*.sec", cb_sec, &cx);

    printf("census sec: files=%zu parse_fail(trunc=%zu bad_version=%zu other=%zu)\n",
           c.files, c.fail_etrunc, c.fail_emagic, c.fail_other);
    printf("census sec: version NO_INFO=%zu TILE_SCRIPTS=%zu ALL_SCRIPTS=%zu BASIC=%zu FULL=%zu out_of_range=%zu\n",
           c.ver[0], c.ver[1], c.ver[2], c.ver[3], c.ver[4], c.ver_bad);
    printf("census sec: lights total=%zu sectors_with_lights=%zu min=%zu max=%zu ; flags OFF=%zu DARK=%zu ANIM=%zu INDOOR=%zu OUTDOOR=%zu\n",
           c.lights_total, c.sectors_with_lights, c.first ? c.lights_min : 0, c.lights_max,
           c.lightflag[0], c.lightflag[1], c.lightflag[2], c.lightflag[3], c.lightflag[4]);
    printf("census sec: tile_sectors=%zu u32 bit popcount:", c.tile_sectors);
    for (int b = 0; b < 32; b++) { printf(" %zu", c.tilebit[b]); }
    printf("\n");
    printf("census sec: roofs present=%zu absent=%zu\n", c.roofed, c.unroofed);
    printf("census sec: blockmask sectors=%zu blocked_tiles_total=%zu\n", c.blockmask_sectors, c.blocked_tiles_total);
    printf("census sec: objects declared_total=%lld discovered_total=%lld (failed_or_partial=%zu) accounting_ok=%zu bad=%zu\n",
           c.declared_total, c.discovered_total, c.failed_objects_total, c.accounting_ok, c.accounting_bad);
    obj_census_print("census sec", &c.oc);
    /* --- spikes (one line each) --- */
    printf("SPIKE MS-KEY: filenames numeric=%zu non-numeric=%zu ; shape 32bit=%zu 64bit=%zu ; coords in-grid=%zu out-of-grid=%zu bounds-unavailable=%zu max(sx=%u,sy=%u)\n",
           c.key_numeric, c.key_nonnumeric, c.key_shape32, c.key_shape64,
           c.key_coords_ok, c.key_coords_bad, c.key_bounds_unavail, c.key_max_sx, c.key_max_sy);
    printf("SPIKE MS-LIGHT: assumed 48B_per_light; sectors_with_lights=%zu (non-48 => parse fails above)\n", c.sectors_with_lights);
    printf("SPIKE MS-LIGHT-EXT: sectors failing accounting with lights present=%zu (extended-variant candidates)\n",
           c.light_accounting_bad);
    printf("SPIKE MS-TILEBITS: see per-bit popcount above (live vs always-zero bits)\n");
    printf("SPIKE MS-ROOF: roofed sectors=%zu (roof-entry meaning undecoded)\n", c.roofed);
    printf("SPIKE MS-0003SIZE: BASIC+ sectors=%zu accounting_ok_with_24B=%zu failed=%zu\n",
           c.basic_plus, c.basic_plus_ok, c.basic_plus - c.basic_plus_ok);
    printf("SPIKE MS-OBJPAD: sectors_needing_resync=%zu total_gap_bytes=%zu\n", c.resync_sectors, c.gap_bytes_total);
    return 0;
}

/* ---- census mob ---- */
typedef struct {
    size_t files, fail;
    size_t trailing_nonzero;
    obj_census oc;
} mob_census;

static int cb_mob(const char *path, void *user)
{
    census_ctx *cx = user;
    mob_census *c = cx->acc;
    char err[256]; size_t len = 0;
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    c->files++;
    arc_mob *m = NULL;
    arc_mob_parse(buf, len, NULL, NULL, &m);
    if (m) {
        const arc_obj *o = arc_mob_object(m);
        obj_census_add(&c->oc, o);
        if (!arc_mob_ok(m)) { c->fail++; }
        if (arc_mob_trailing(m)) { c->trailing_nonzero++; }
        arc_mob_free(m);
    }
    free(buf);
    return 0;
}

static int census_mob(arc_vfs *v)
{
    mob_census c; memset(&c, 0, sizeof c);
    census_ctx cx = { v, &c };
    arc_vfs_enumerate(v, "*.mob", cb_mob, &cx);
    printf("census mob: files=%zu not_clean=%zu trailing_nonzero=%zu\n", c.files, c.fail, c.trailing_nonzero);
    obj_census_print("census mob", &c.oc);
    return 0;
}

/* ---- census map ---- */
typedef struct {
    size_t prp_files, prp_ok, prp_limit960, prp_axis_equal, prp_axis_differ;
    size_t tdf_files, tdf_parse_fail, tdf_vleon1_noptr, tdf_vleon1_simple, tdf_vleon1_comp, tdf_arcnet, tdf_unknown;
    size_t sbf_files; long long sbf_blocked_total;
    size_t jmp_files; size_t jmp_recsizes[8]; size_t jmp_recsize_val[8]; size_t jmp_recsize_n;
    size_t startloc_files, mapinfo_files;
} map_census;

static int cb_prp(const char *path, void *user)
{
    (void)path; census_ctx *cx = user; map_census *c = cx->acc;
    char err[256]; size_t len = 0;
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    c->prp_files++;
    arc_map_prp p;
    if (arc_map_prp_parse(buf, len, &p) == ARC_FMT_OK) {
        c->prp_ok++;
        if (p.limit_x == 960 && p.limit_y == 960) { c->prp_limit960++; }
        if (p.limit_x == p.limit_y) { c->prp_axis_equal++; } else { c->prp_axis_differ++; }
    }
    free(buf);
    return 0;
}

static int cb_tdf(const char *path, void *user)
{
    (void)path; census_ctx *cx = user; map_census *c = cx->acc;
    char err[256]; size_t len = 0;
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    c->tdf_files++;
    arc_tdf t;
    int rc = arc_tdf_parse(buf, len, &t);
    /* Count parse failures (truncated header/grid, unrecognised form) SEPARATELY
     * from the detected header form — a truncated simple grid still "detects" as
     * vleon1/simple but must not be reported as a clean parse (SA-10 §9.2). */
    if (rc != ARC_FMT_OK) { c->tdf_parse_fail++; }
    if (t.form == ARC_TDF_ARCNET) { c->tdf_arcnet++; }
    else if (t.form == ARC_TDF_VLEON1) {
        if (t.mode == ARC_TDF_MODE_NOPTR) { c->tdf_vleon1_noptr++; }
        else if (t.mode == ARC_TDF_MODE_COMPRESSED) { c->tdf_vleon1_comp++; }
        else { c->tdf_vleon1_simple++; }
    } else { c->tdf_unknown++; }
    free(buf);
    return 0;
}

static int cb_sbf(const char *path, void *user)
{
    (void)path; census_ctx *cx = user; map_census *c = cx->acc;
    char err[256]; size_t len = 0;
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    c->sbf_files++;
    arc_map_sbf s;
    if (arc_map_sbf_parse(buf, len, &s) == ARC_FMT_OK) { c->sbf_blocked_total += s.count; }
    free(buf);
    return 0;
}

static int cb_jmp(const char *path, void *user)
{
    (void)path; census_ctx *cx = user; map_census *c = cx->acc;
    char err[256]; size_t len = 0;
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    c->jmp_files++;
    arc_map_jmp_info j;
    if (arc_map_jmp_probe(buf, len, &j) == ARC_FMT_OK && j.record_size_known) {
        size_t k;
        for (k = 0; k < c->jmp_recsize_n; k++) { if (c->jmp_recsize_val[k] == j.record_size) { c->jmp_recsizes[k]++; break; } }
        if (k == c->jmp_recsize_n && c->jmp_recsize_n < 8) {
            c->jmp_recsize_val[c->jmp_recsize_n] = j.record_size;
            c->jmp_recsizes[c->jmp_recsize_n] = 1;
            c->jmp_recsize_n++;
        }
    }
    free(buf);
    return 0;
}

static int cb_startloc(const char *path, void *user) { (void)path; ((map_census *)((census_ctx *)user)->acc)->startloc_files++; return 0; }
static int cb_mapinfo(const char *path, void *user)  { (void)path; ((map_census *)((census_ctx *)user)->acc)->mapinfo_files++; return 0; }

static int census_map(arc_vfs *v)
{
    map_census c; memset(&c, 0, sizeof c);
    census_ctx cx = { v, &c };
    arc_vfs_enumerate(v, "*.prp", cb_prp, &cx);
    arc_vfs_enumerate(v, "*.tdf", cb_tdf, &cx);
    arc_vfs_enumerate(v, "*.sbf", cb_sbf, &cx);
    arc_vfs_enumerate(v, "*.jmp", cb_jmp, &cx);
    arc_vfs_enumerate(v, "*startloc.txt", cb_startloc, &cx);
    arc_vfs_enumerate(v, "*mapinfo.txt", cb_mapinfo, &cx);

    printf("census map: prp files=%zu parsed=%zu limit960=%zu\n", c.prp_files, c.prp_ok, c.prp_limit960);
    printf("census map: tdf files=%zu parse_fail=%zu vleon1(noptr=%zu simple=%zu compressed=%zu) arcnet=%zu unknown=%zu\n",
           c.tdf_files, c.tdf_parse_fail, c.tdf_vleon1_noptr, c.tdf_vleon1_simple, c.tdf_vleon1_comp, c.tdf_arcnet, c.tdf_unknown);
    printf("census map: sbf files=%zu blocked_sectors_total=%lld\n", c.sbf_files, c.sbf_blocked_total);
    printf("census map: jmp files=%zu record_sizes=", c.jmp_files);
    for (size_t k = 0; k < c.jmp_recsize_n; k++) { printf(" %zuB:%zu", c.jmp_recsize_val[k], c.jmp_recsizes[k]); }
    printf("\n");
    printf("SPIKE TM-PRPAXIS: limitX==limitY=%zu differ=%zu (expect limit==960 on shipping maps=%zu)\n",
           c.prp_axis_equal, c.prp_axis_differ, c.prp_limit960);
    printf("SPIKE TM-TDFVER: vleon1=%zu arcnet=%zu unknown=%zu parse_fail=%zu\n",
           c.tdf_vleon1_noptr + c.tdf_vleon1_simple + c.tdf_vleon1_comp, c.tdf_arcnet, c.tdf_unknown, c.tdf_parse_fail);
    printf("SPIKE TM-JMP: record sizes observed=%zu (layout still unpinned)\n", c.jmp_recsize_n);
    printf("SPIKE TM-TEXT: startloc.txt=%zu mapinfo.txt=%zu (layouts undocumented)\n",
           c.startloc_files, c.mapinfo_files);
    return 0;
}

/* ---- census save (SA-17 §16, AGGREGATE COUNTS ONLY — never a slot name,
 * payload path, save string or object/field value, LEGAL §3/§6) ------------ */
/* Saves live on disk under modules\<m>\save\ (NOT in the SA-01 DAT VFS, §0): on
 * a real Mac run the slots are reached only if the save folder is enumerable by
 * the VFS as a loose layer. No save data is on this box, so this reports 0 and
 * is wired for the B-070 byte-truth run. */
typedef struct {
    size_t tfai_files, tfai_parse_fail, tfai_with_trailing;
    size_t tfaf_present, integrity_ok, integrity_bad;
    size_t gsi_files, gsi_parse_fail, gsi_ver0, gsi_ver_other;
    size_t payloads, cat_mapstate, cat_mes, cat_tmf, cat_datasav, cat_data2, cat_raw;
    size_t md_files, md_clean, mdy_files, mdy_clean, mdy_with_tail;
    size_t data2_files; long data2_state_min, data2_state_max; int data2_seen;
    size_t coop_sidecars;
    obj_census oc;   /* object version/outcome histogram over md + mdy objects */
} save_census;

/* Replace the extension of a sibling-slot path (".tfai" -> ext). ext includes
 * the leading dot. Returns 1 on success. */
static int sibling_ext(const char *tfai_path, const char *ext, char *out, size_t cap)
{
    size_t n = strlen(tfai_path), dot = n;
    for (size_t i = n; i-- > 0;) {
        if (tfai_path[i] == '.') { dot = i; break; }
        if (tfai_path[i] == '\\' || tfai_path[i] == '/') { break; }
    }
    if (dot == n || dot + strlen(ext) + 1 > cap) { return 0; }
    memcpy(out, tfai_path, dot);
    memcpy(out + dot, ext, strlen(ext) + 1);
    return 1;
}

/* Extract one payload by name tail (e.g. "mobile.md") and feed the object
 * census from it; used for the §16 check-4 object-version histogram. */
static void save_census_objects(save_census *c, const arc_tfai_entry *f,
                                 const uint8_t *tfaf, size_t tfaf_len)
{
    const uint8_t *p = NULL; size_t pl = 0;
    if (arc_tfaf_extract(f, tfaf, tfaf_len, &p, &pl) != ARC_FMT_OK) { return; }
    const char *base = basename_bs(f->path);
    if (ends_ci(base, "mobile.md")) {
        c->md_files++;
        arc_save_md *m = NULL;
        if (arc_save_md_parse(p, pl, NULL, NULL, &m) == ARC_FMT_OK) { c->md_clean++; }
        for (size_t i = 0; m && i < arc_save_md_count(m); i++) {
            arc_save_md_record r;
            if (arc_save_md_record_at(m, i, &r) != ARC_FMT_OK) { continue; }
            arc_obj o; memset(&o, 0, sizeof o);
            o.version = (int32_t)r.version; o.object_type = r.object_type;
            o.is_prototype = r.is_prototype; o.outcome = r.obj_outcome;
            o.stopped_bit = 0;
            obj_census_add(&c->oc, &o);
        }
        arc_save_md_free(m);
    } else if (ends_ci(base, "mobile.mdy")) {
        c->mdy_files++;
        arc_save_mdy *m = NULL;
        int rc = arc_save_mdy_parse(p, pl, NULL, NULL, &m);
        if (rc == ARC_FMT_OK) { c->mdy_clean++; }
        size_t tl = 0;
        if (m && arc_save_mdy_tail(m, &tl) && tl) { c->mdy_with_tail++; }
        for (size_t i = 0; m && i < arc_save_mdy_count(m); i++) {
            arc_obj o;
            if (arc_save_mdy_object_at(m, i, &o) >= 0) { obj_census_add(&c->oc, &o); }
        }
        arc_save_mdy_free(m);
    } else if (ends_ci(base, "data2.sav")) {
        arc_data2 v;
        if (arc_data2_open(p, pl, &v) == ARC_FMT_OK) {
            c->data2_files++;
            for (size_t i = 0; i < v.pair_count; i++) {
                arc_data2_pair pr;
                if (arc_data2_pair_at(&v, i, &pr) != ARC_FMT_OK) { break; }
                if (!c->data2_seen || pr.state < c->data2_state_min) { c->data2_state_min = pr.state; }
                if (!c->data2_seen || pr.state > c->data2_state_max) { c->data2_state_max = pr.state; }
                c->data2_seen = 1;
            }
        }
    } else if (ends_ci(base, "coop.sav")) {
        arc_coop_sav cs;
        if (arc_coop_sav_parse(p, pl, &cs) == ARC_FMT_OK) { c->coop_sidecars++; }
    }
}

static int cb_save(const char *path, void *user)
{
    census_ctx *cx = user;
    save_census *c = cx->acc;
    char err[256]; size_t len = 0;
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    c->tfai_files++;

    arc_tfai *ix = NULL;
    int rc = arc_tfai_parse(buf, len, &ix);
    free(buf);
    if (rc != ARC_FMT_OK) { c->tfai_parse_fail++; arc_tfai_free(ix); return 0; }
    if (arc_tfai_trailing_bytes(ix) > 0) { c->tfai_with_trailing++; }

    /* companion .tfaf: integrity (§16 check 2) + payload classification (§5). */
    char tfaf_path[1024];
    uint8_t *tfaf = NULL; size_t tfaf_len = 0;
    if (sibling_ext(path, ".tfaf", tfaf_path, sizeof tfaf_path)) {
        tfaf = arc_vfs_read(cx->v, tfaf_path, &tfaf_len, err, sizeof err);
        if (tfaf) {
            c->tfaf_present++;
            if (arc_tfaf_check(ix, tfaf_len) == ARC_FMT_OK) { c->integrity_ok++; }
            else { c->integrity_bad++; }
        }
    }
    for (size_t i = 0; i < arc_tfai_file_count(ix); i++) {
        const arc_tfai_entry *f = arc_tfai_file_at(ix, i);
        c->payloads++;
        switch (arc_save_classify(f->path)) {
        case ARC_SAVE_MAPSTATE: c->cat_mapstate++; break;
        case ARC_SAVE_MES:      c->cat_mes++; break;
        case ARC_SAVE_TMF:      c->cat_tmf++; break;
        case ARC_SAVE_DATASAV:  c->cat_datasav++; break;
        case ARC_SAVE_DATA2SAV: c->cat_data2++; break;
        case ARC_SAVE_RAW:      c->cat_raw++; break;
        }
        if (tfaf) { save_census_objects(c, f, tfaf, tfaf_len); }
    }
    free(tfaf);

    /* companion .gsi: version histogram (§16 check 3). */
    char gsi_path[1024];
    if (sibling_ext(path, ".gsi", gsi_path, sizeof gsi_path)) {
        size_t gl = 0;
        uint8_t *g = arc_vfs_read(cx->v, gsi_path, &gl, err, sizeof err);
        if (g) {
            c->gsi_files++;
            arc_gsi gsi;
            if (arc_gsi_parse(g, gl, &gsi) == ARC_FMT_OK) {
                if (gsi.version == ARC_GSI_VERSION) { c->gsi_ver0++; } else { c->gsi_ver_other++; }
            } else { c->gsi_parse_fail++; }
            free(g);
        }
    }
    arc_tfai_free(ix);
    return 0;
}

static int census_save(arc_vfs *v)
{
    save_census c; memset(&c, 0, sizeof c);
    census_ctx cx = { v, &c };
    arc_vfs_enumerate(v, "*.tfai", cb_save, &cx);

    printf("census save: tfai files=%zu parse_fail=%zu with_trailing=%zu ; tfaf present=%zu integrity_ok=%zu bad=%zu\n",
           c.tfai_files, c.tfai_parse_fail, c.tfai_with_trailing, c.tfaf_present, c.integrity_ok, c.integrity_bad);
    printf("census save: gsi files=%zu parse_fail=%zu version0=%zu other=%zu\n",
           c.gsi_files, c.gsi_parse_fail, c.gsi_ver0, c.gsi_ver_other);
    printf("census save: payloads=%zu categories mapstate=%zu mes=%zu tmf=%zu data.sav=%zu data2.sav=%zu raw=%zu\n",
           c.payloads, c.cat_mapstate, c.cat_mes, c.cat_tmf, c.cat_datasav, c.cat_data2, c.cat_raw);
    printf("census save: mobile.md files=%zu clean=%zu ; mobile.mdy files=%zu clean=%zu with_v2_tail=%zu\n",
           c.md_files, c.md_clean, c.mdy_files, c.mdy_clean, c.mdy_with_tail);
    printf("census save: data2.sav files=%zu state_range=[%ld..%ld] (expect [-1..32]) ; coop_sidecars=%zu\n",
           c.data2_files, c.data2_seen ? c.data2_state_min : 0, c.data2_seen ? c.data2_state_max : 0,
           c.coop_sidecars);
    obj_census_print("census save", &c.oc);
    printf("SPIKE SV-VER: saved object-header versions (08, 77, other) above; advisory only (§9)\n");
    printf("SPIKE SV-MD_SV-MDY: md clean + mdy no-tail counts above drive the diff or dynamic framing checks (B-070)\n");
    return 0;
}

/* --- SCR info/dump (SA-06) ------------------------------------------------ */

static const char *sap_name(int i)
{
    static const char *n[SAP_COUNT] = {
        "Examine", "Use", "Destroy", "Unlock", "Get", "Drop", "Throw", "Hit",
        "Miss", "Dialog", "FirstHeartbeat", "CatchingThiefPc", "Dying",
        "EnterCombat", "ExitCombat", "StartCombat", "EndCombat", "BuyObject",
        "Resurrect", "Heartbeat", "LeaderKilling", "InsertItem", "WillKos",
        "TakingDamage", "WieldOn", "WieldOff", "CritterHits", "NewSector",
        "RemoveItem", "LeaderSleeping", "Bust", "DialogOverride", "Transfer",
        "CaughtThief", "CriticalHit", "CriticalMiss" };
    return (i >= 0 && i < SAP_COUNT) ? n[i] : "?";
}

static int do_scr(const uint8_t *buf, size_t len, int dump)
{
    arc_scr *s = NULL;
    int rc = arc_scr_parse(buf, len, &s);
    if (rc != ARC_SCR_OK) { fprintf(stderr, "scr: %s\n", arc_scr_strerror(rc)); return 1; }

    int32_t n = arc_scr_num_entries(s);
    printf("scr: flags=0x%04x num_entries=%d max_entries=%d size=%zu trailing=%zu\n",
           arc_scr_flags(s), n, arc_scr_max_entries(s),
           arc_scr_total(s), arc_scr_trailing(s));
    printf("scr: trap=%d radius=%d unknown_flag_bits=%d hdr_flags=0x%x hdr_counters=0x%x ptr=%d\n",
           arc_scr_is_trap(s), arc_scr_trigger_radius(s), arc_scr_has_unknown_flag_bits(s),
           arc_scr_hdr_flags(s), arc_scr_hdr_counters(s), arc_scr_ptr(s));

    size_t active = 0, empty = 0;
    for (int32_t i = 0; i < n; i++) {
        arc_scr_entry e;
        if (arc_scr_entry_at(s, i, &e) != ARC_SCR_OK) { continue; }
        if (arc_scr_entry_is_empty(&e)) { empty++; continue; }
        active++;
        if (dump) {
            printf("  entry %d (%s): cond=%d then=%d else=%d\n",
                   i, sap_name(i), e.cond_type, e.then_act.type, e.else_act.type);
        }
    }
    printf("scr: entries active=%zu empty=%zu (byte_accounting %s)\n",
           active, empty, arc_scr_trailing(s) == 0 ? "ok" : "MISMATCH");
    arc_scr_free(s);
    return 0;
}

static int do_bik(const uint8_t *buf, size_t len, int dump)
{
    arc_bik *b = NULL;
    int rc = arc_bik_open(buf, len, &b);
    if (rc != ARC_FMT_OK) {
        fprintf(stderr, "bik: %s\n", arc_fmt_strerror(rc));
        return 1;
    }

    arc_bik_info info;
    (void)arc_bik_get_info(b, &info);
    if ((size_t)info.file_size != len) {
        fprintf(stderr, "bik: byte_accounting MISMATCH (declared=%u actual=%zu)\n",
                info.file_size, len);
        arc_bik_free(b);
        return 1;
    }

    printf("bik: fourcc=%s frames=%u size=%ux%u fps=%u/%u audio_tracks=%u file_size=%u\n",
           info.fourcc, info.frame_count, info.width, info.height,
           info.fps_num, info.fps_den, info.audio_track_count, info.file_size);

    for (uint32_t t = 0u; t < info.audio_track_count; t++) {
        arc_bik_audio_track_info tr;
        if (arc_bik_audio_track(b, t, &tr) == ARC_FMT_OK) {
            printf("  audio[%u]: rate=%u ch=%u flags=0x%04x id=%u max_in=%u\n",
                   t, (unsigned)tr.sample_rate, (unsigned)tr.channels,
                   (unsigned)tr.flags, tr.track_id, tr.max_in_size);
        }
    }

    uint32_t keyframes = 0u;
    for (uint32_t f = 0u; f < info.frame_count; f++) {
        arc_bik_frame_view v;
        rc = arc_bik_demux_frame(b, f, &v);
        if (rc != ARC_FMT_OK) {
            fprintf(stderr, "bik: frame %u demux error: %s\n",
                    f, arc_fmt_strerror(rc));
            arc_bik_free(b);
            return 1;
        }
        if (v.is_keyframe) { keyframes++; }
        if (dump) {
            printf("  frame[%u]: len=%zu video_len=%zu keyframe=%d audio_pkts=%u\n",
                   f, v.frame_len, v.video_len, v.is_keyframe,
                   v.audio_packet_count);
        }
    }

    printf("bik: keyframes=%u/%u (byte_accounting ok)\n",
           keyframes, info.frame_count);
    arc_bik_free(b);
    return 0;
}

/* --- census (SA-06 §14, aggregate stats only) ----------------------------- */
/* distinct (opcode,slot,op_type) tuple bitsets (§14 check 5). */
#define TUP_COND (SCT_COUNT * ARC_SCR_NOPERANDS * 256)
#define TUP_ACT  (SAT_COUNT * ARC_SCR_NOPERANDS * 256)
/* Cap on distinct num_entries values tracked by the census (§14 check 3). */
#define NE_DIST_CAP 256

/* One bucket of the num_entries value:count histogram. */
typedef struct { long value; unsigned long count; } ne_bucket;

typedef struct {
    arc_vfs *vfs;
    /* file-level: `files` counts every .scr enumerated; `ok` counts only those
     * that read + parsed. Statistics (min/max init, mean denominators) use `ok`
     * so a failed parse never skews the numbers (Codex CR r2). */
    unsigned long files, ok, parse_fail, byte_mismatch;
    unsigned long ptr_nz, hdrf_nz, hdrc_nz, unk_flag_bits;
    /* num_entries distribution */
    long ne_min, ne_max; unsigned long ne_total; int ne_seen;
    /* num_entries value:count histogram (§14 check 3, S1b entry-indexing).
     * Bounded: at most NE_DIST_CAP distinct values are tracked; any further
     * distinct value folds into ne_dist_over. Reported sorted by value. */
    ne_bucket ne_dist[NE_DIST_CAP];
    int ne_dist_n; unsigned long ne_dist_over;
    /* size distribution (bytes) */
    size_t sz_min, sz_max, sz_total;
    /* opcode census (§14 check 4): per-opcode usage + out-of-range */
    unsigned long cond_use[SCT_COUNT], act_use[SAT_COUNT];
    unsigned long cond_oor, act_oor;
    /* attachment-point usage (§14 check 3/7): active entry per index */
    unsigned long sap_active[SAP_COUNT], sap_over;
    /* SF flag bit histogram (§14 check 6) */
    unsigned long sf_bit[16];
    /* dialog-action occurrences (§9 link, scr side) */
    unsigned long dialog_actions;
    /* (opcode,slot,op_type) tuple HISTOGRAM (§14 check 5): per-tuple counts +
     * distinct-tuple totals. Counts (not just presence) so B-062 can tell
     * different operand signatures apart (Codex finding 7). */
    unsigned long *tup_cond, *tup_act;
    unsigned long  tup_cond_n, tup_act_n;
} scr_census;

static void tup_add(unsigned long *counts, unsigned long *distinct, long idx)
{
    if (idx < 0) { return; }
    if (counts[idx] == 0) { (*distinct)++; }
    counts[idx]++;
}

/* Tally one num_entries value into the bounded value:count histogram. */
static void ne_dist_add(scr_census *c, long v)
{
    for (int i = 0; i < c->ne_dist_n; i++) {
        if (c->ne_dist[i].value == v) { c->ne_dist[i].count++; return; }
    }
    if (c->ne_dist_n < NE_DIST_CAP) {
        c->ne_dist[c->ne_dist_n].value = v;
        c->ne_dist[c->ne_dist_n].count = 1;
        c->ne_dist_n++;
    } else {
        c->ne_dist_over++;
    }
}

/* qsort comparator: order the histogram by num_entries value, ascending. */
static int ne_dist_cmp(const void *a, const void *b)
{
    long va = ((const ne_bucket *)a)->value;
    long vb = ((const ne_bucket *)b)->value;
    return (va > vb) - (va < vb);
}

static void census_operands(scr_census *c, int is_action, int32_t op,
                            const arc_scr_operands *o)
{
    if (op < 0) { return; }
    int in_cond_range = !is_action && op < SCT_COUNT;
    int in_act_range  =  is_action && op < SAT_COUNT;
    if (!in_cond_range && !in_act_range) { return; }   /* out-of-range: no tuples */
    for (int slot = 0; slot < ARC_SCR_NOPERANDS; slot++) {
        unsigned t = o->type[slot];
        long idx = ((long)op * ARC_SCR_NOPERANDS + slot) * 256 + (long)t;
        if (is_action) { tup_add(c->tup_act, &c->tup_act_n, idx); }
        else           { tup_add(c->tup_cond, &c->tup_cond_n, idx); }
    }
}

static void census_action(scr_census *c, const arc_scr_action *a)
{
    int32_t op = a->type;
    if (op >= 0 && op < SAT_COUNT) { c->act_use[op]++; } else { c->act_oor++; }
    if (op == SAT_DIALOG) { c->dialog_actions++; }
    census_operands(c, 1, op, &a->ops);
}

static int census_scr_cb(const char *path, void *user)
{
    scr_census *c = user;
    (void)path;
    c->files++;
    size_t len = 0;
    char err[256];
    void *buf = arc_vfs_read(c->vfs, path, &len, err, sizeof err);
    if (!buf) { c->parse_fail++; return 0; }

    arc_scr *s = NULL;
    int rc = arc_scr_parse(buf, len, &s);
    free(buf);
    if (rc != ARC_SCR_OK) { c->parse_fail++; return 0; }
    c->ok++;   /* a successful parse: everything below contributes to the stats */

    if (arc_scr_trailing(s) != 0) { c->byte_mismatch++; }
    if (arc_scr_ptr(s) != 0)          { c->ptr_nz++; }
    if (arc_scr_hdr_flags(s) != 0)    { c->hdrf_nz++; }
    if (arc_scr_hdr_counters(s) != 0) { c->hdrc_nz++; }
    if (arc_scr_has_unknown_flag_bits(s)) { c->unk_flag_bits++; }

    uint32_t fl = arc_scr_flags(s);
    for (int b = 0; b < 16; b++) { if (fl & (1u << b)) { c->sf_bit[b]++; } }

    int32_t n = arc_scr_num_entries(s);
    if (!c->ne_seen || n < c->ne_min) { c->ne_min = n; }
    if (!c->ne_seen || n > c->ne_max) { c->ne_max = n; }
    c->ne_seen = 1; c->ne_total += (unsigned long)n;
    ne_dist_add(c, n);

    size_t sz = arc_scr_total(s);
    if (c->ok == 1 || sz < c->sz_min) { c->sz_min = sz; }
    if (c->ok == 1 || sz > c->sz_max) { c->sz_max = sz; }
    c->sz_total += sz;

    for (int32_t i = 0; i < n; i++) {
        arc_scr_entry e;
        if (arc_scr_entry_at(s, i, &e) != ARC_SCR_OK) { continue; }
        if (arc_scr_entry_is_empty(&e)) { continue; }
        if (i < SAP_COUNT) { c->sap_active[i]++; } else { c->sap_over++; }
        int32_t ct = e.cond_type;
        if (ct >= 0 && ct < SCT_COUNT) { c->cond_use[ct]++; } else { c->cond_oor++; }
        census_operands(c, 0, ct, &e.cond);
        census_action(c, &e.then_act);
        census_action(c, &e.else_act);
    }
    arc_scr_free(s);
    return 0;
}

/* --- check 10 output block (B-065a follow-up; §14 item 11): candidate agreement
 * Re-derives the SA-06 §14.2 clean-slot classification from the ON-DISK
 * (opcode,slot,tag) tuple histogram (check 5) and diffs it against the folded
 * candidate table arc_vm_candidate_signature(). §14.2 derivation, as published:
 * a slot is CLEAN when >= 95 % of the opcode's records carry a tag <= 23
 * (inside an enum); V when >= 95 % of the records are also <= 6
 * (SVT-compatible); F otherwise (tags 7..23 present, SFO-only). The threshold
 * is evaluated exactly in integers (x*20 >= n*19), never in floating point
 * (D-026). Aggregate-only output: opcode/slot numbers + class letters — the
 * same tag/opcode domain check 4/5 already print — never paths, names or
 * operand values (LEGAL §3/§6). A disagreement is a DATA FACT reported for the
 * next Mac census fold, not a tool error. */
enum { CAND_V = 0, CAND_F = 1, CAND_NONE = 2 };   /* class codes, disk & table */

/* Disk class of (opcode,slot) from the tuple histogram; needs the opcode's
 * record count (every record contributes exactly one tag per slot). */
static int cand_disk_class(const unsigned long *tup, int op, int slot,
                           unsigned long records)
{
    if (records == 0) { return CAND_NONE; }
    const unsigned long *n = tup + ((size_t)op * ARC_SCR_NOPERANDS + slot) * 256;
    unsigned long le23 = 0, le6 = 0;
    for (int t = 0; t <= 23; t++) {
        le23 += n[t];
        if (t <= 6) { le6 += n[t]; }
    }
    if (le23 * 20 < records * 19) { return CAND_NONE; }   /* not clean      */
    return le6 * 20 >= records * 19 ? CAND_V : CAND_F;
}

typedef struct {
    unsigned long ops, agree, differ;         /* per-opcode rows             */
    unsigned long cells_agree, cells_differ;  /* per (opcode,slot) cells     */
    unsigned long off[3][3];                  /* [disk][table] off-diagonal   */
    unsigned long rows_total, rows_seen;      /* table rows vs rows exercised */
} cand_check;

static const char cand_name[3] = { 'V', 'F', '-' };

static void check10_side(cand_check *k, int is_action, int count,
                         const unsigned long *tup, const unsigned long *use)
{
    char mm[64][24];                          /* bounded mismatch cell list   */
    const int mm_cap = (int)(sizeof mm / sizeof mm[0]);
    int mm_n = 0;
    for (int op = 0; op < count; op++) {
        arc_vm_opkind sig[ARC_SCR_NOPERANDS];
        int has_row = arc_vm_candidate_signature(is_action, op, sig);
        if (has_row) { k->rows_total++; }
        unsigned long records = use[op];
        if (records == 0) { continue; }       /* not on disk: cannot verify   */
        k->ops++;
        if (has_row) { k->rows_seen++; }
        int row_ok = 1;
        for (int slot = 0; slot < ARC_SCR_NOPERANDS; slot++) {
            int disk = cand_disk_class(tup, op, slot, records);
            int table = !has_row || sig[slot] == ARC_OPK_NONE   ? CAND_NONE
                        : sig[slot] == ARC_OPK_VALUE            ? CAND_V
                                                                : CAND_F;
            if (disk == table) { k->cells_agree++; continue; }
            k->cells_differ++;
            k->off[disk][table]++;
            row_ok = 0;
            if (mm_n < mm_cap) {
                snprintf(mm[mm_n], sizeof mm[mm_n], "%s.%d.%d=%c>%c",
                         is_action ? "sat" : "sct", op, slot,
                         cand_name[disk], cand_name[table]);
                mm_n++;
            }
        }
        if (row_ok) { k->agree++; } else { k->differ++; }
    }
    if (k->differ) {
        /* No '/' or '\' anywhere in census output (path-leak guard, LEGAL
         * §3/§4 — enforced by test_fmt_census Part B): disk>table. */
        printf("census scr: check 10 mismatch cells (opcode.slot disk>table):");
        for (int i = 0; i < mm_n; i++) { printf(" %s", mm[i]); }
        if (k->cells_differ > (unsigned long)mm_cap) {
            printf(" (+%lu more)", k->cells_differ - mm_cap);
        }
        printf("\n");
    }
}

static void check10_scr(const scr_census *c)
{
    cand_check kc, ka;
    memset(&kc, 0, sizeof kc);
    memset(&ka, 0, sizeof ka);
    check10_side(&kc, 0, SCT_COUNT, c->tup_cond, c->cond_use);
    check10_side(&ka, 1, SAT_COUNT, c->tup_act, c->act_use);
    printf("census scr: check 10 candidate agreement: cond_ops=%lu cond_agree=%lu "
           "cond_differ=%lu act_ops=%lu act_agree=%lu act_differ=%lu\n",
           kc.ops, kc.agree, kc.differ, ka.ops, ka.agree, ka.differ);
    /* Off-diagonal taxonomy, disk vs table, summed over cond+act. */
    printf("census scr: check 10 slot cells: cond_agree=%lu cond_differ=%lu "
           "act_agree=%lu act_differ=%lu (VF=%lu FV=%lu Vnone=%lu Fnone=%lu "
           "noneV=%lu noneF=%lu)\n",
           kc.cells_agree, kc.cells_differ, ka.cells_agree, ka.cells_differ,
           kc.off[CAND_V][CAND_F] + ka.off[CAND_V][CAND_F],
           kc.off[CAND_F][CAND_V] + ka.off[CAND_F][CAND_V],
           kc.off[CAND_V][CAND_NONE] + ka.off[CAND_V][CAND_NONE],
           kc.off[CAND_F][CAND_NONE] + ka.off[CAND_F][CAND_NONE],
           kc.off[CAND_NONE][CAND_V] + ka.off[CAND_NONE][CAND_V],
           kc.off[CAND_NONE][CAND_F] + ka.off[CAND_NONE][CAND_F]);
    printf("census scr: check 10 unexercised table rows: cond=%lu act=%lu\n",
           kc.rows_total - kc.rows_seen, ka.rows_total - ka.rows_seen);
}

static int census_scr(arc_vfs *v)
{
    scr_census c;
    memset(&c, 0, sizeof c);
    c.vfs = v;
    c.tup_cond = calloc(TUP_COND, sizeof *c.tup_cond);
    c.tup_act  = calloc(TUP_ACT, sizeof *c.tup_act);
    if (!c.tup_cond || !c.tup_act) {
        fprintf(stderr, "census: out of memory\n");
        free(c.tup_cond); free(c.tup_act); return 1;
    }

    arc_vfs_enumerate(v, "*.scr", census_scr_cb, &c);

    printf("census scr: files=%lu parsed=%lu byte_mismatch=%lu\n",
           c.files, c.ok, c.byte_mismatch);
    printf("census scr: parse_fail=%lu\n", c.parse_fail);
    printf("census scr: ptr_nonzero=%lu hdr_flags_nonzero=%lu hdr_counters_nonzero=%lu unknown_flag_bits=%lu\n",
           c.ptr_nz, c.hdrf_nz, c.hdrc_nz, c.unk_flag_bits);
    /* Distributions are over successfully parsed files only (`ok`), never the
     * full enumerated count (`files`), so a failed parse cannot pull a mean
     * down or hold a minimum at its zero-initialised value (Codex CR r2). */
    if (c.ok) {
        printf("census scr: num_entries min=%ld max=%ld mean=%.1f\n",
               c.ne_min, c.ne_max, (double)c.ne_total / (double)c.ok);
        /* §14 check 3 (S1b entry-indexing): the full num_entries value:count
         * distribution over parsed files only, sorted ascending by value and
         * bounded to NE_DIST_CAP distinct values (overflow reported). */
        qsort(c.ne_dist, (size_t)c.ne_dist_n, sizeof *c.ne_dist, ne_dist_cmp);
        printf("census scr: num_entries distribution (value=count):");
        for (int i = 0; i < c.ne_dist_n; i++) {
            printf(" %ld=%lu", c.ne_dist[i].value, c.ne_dist[i].count);
        }
        if (c.ne_dist_over) {
            printf(" (+%lu beyond %d distinct values)", c.ne_dist_over, NE_DIST_CAP);
        }
        printf("\n");
        printf("census scr: size bytes min=%zu max=%zu mean=%.0f\n",
               c.sz_min, c.sz_max, (double)c.sz_total / (double)c.ok);
    }
    printf("census scr: distinct_cond_tuples=%lu distinct_act_tuples=%lu (opcode,slot,op_type)\n",
           c.tup_cond_n, c.tup_act_n);
    printf("census scr: cond_out_of_range=%lu act_out_of_range=%lu dialog_actions=%lu sap_over_35=%lu\n",
           c.cond_oor, c.act_oor, c.dialog_actions, c.sap_over);

    printf("census scr: SCT usage (nonzero):");
    for (int i = 0; i < SCT_COUNT; i++) { if (c.cond_use[i]) { printf(" %d=%lu", i, c.cond_use[i]); } }
    printf("\n");
    printf("census scr: SAT usage (nonzero):");
    for (int i = 0; i < SAT_COUNT; i++) { if (c.act_use[i]) { printf(" %d=%lu", i, c.act_use[i]); } }
    printf("\n");
    printf("census scr: SAP active-entry count:");
    for (int i = 0; i < SAP_COUNT; i++) { printf(" %d=%lu", i, c.sap_active[i]); }
    printf("\n");
    printf("census scr: SF bit histogram:");
    for (int b = 0; b < 16; b++) { if (c.sf_bit[b]) { printf(" bit%d=%lu", b, c.sf_bit[b]); } }
    printf("\n");

    /* Full (opcode.slot.op_type)=count histograms (§14 check 5, S1a raw
     * material — no operand VALUES, only the tag identities + frequencies). */
    printf("census scr: cond tuples (opcode.slot.op_type=count):");
    for (int op = 0; op < SCT_COUNT; op++) {
        for (int slot = 0; slot < ARC_SCR_NOPERANDS; slot++) {
            for (int t = 0; t < 256; t++) {
                unsigned long n = c.tup_cond[(op * ARC_SCR_NOPERANDS + slot) * 256 + t];
                if (n) { printf(" %d.%d.%d=%lu", op, slot, t, n); }
            }
        }
    }
    printf("\n");
    printf("census scr: act tuples (opcode.slot.op_type=count):");
    for (int op = 0; op < SAT_COUNT; op++) {
        for (int slot = 0; slot < ARC_SCR_NOPERANDS; slot++) {
            for (int t = 0; t < 256; t++) {
                unsigned long n = c.tup_act[(op * ARC_SCR_NOPERANDS + slot) * 256 + t];
                if (n) { printf(" %d.%d.%d=%lu", op, slot, t, n); }
            }
        }
    }
    printf("\n");

    check10_scr(&c);

    free(c.tup_cond); free(c.tup_act);
    return 0;   /* parse failures are data facts, not a tool error */
}

/* Bounded value:count histogram for the small-integer DLG columns (iq, the
 * PC-option gender gate). Beyond DLG_HIST_CAP distinct values an overflow
 * counter is reported; values are small aggregate gate integers, never text. */
#define DLG_HIST_CAP 64
typedef struct { long value; unsigned long count; } dlg_bucket;
typedef struct { dlg_bucket b[DLG_HIST_CAP]; int n; unsigned long over; } dlg_hist;

static void dlg_hist_add(dlg_hist *h, long v)
{
    for (int i = 0; i < h->n; i++) {
        if (h->b[i].value == v) { h->b[i].count++; return; }
    }
    if (h->n < DLG_HIST_CAP) { h->b[h->n].value = v; h->b[h->n].count = 1; h->n++; }
    else { h->over++; }
}
static int dlg_bucket_cmp(const void *a, const void *b)
{
    long x = ((const dlg_bucket *)a)->value, y = ((const dlg_bucket *)b)->value;
    return (x > y) - (x < y);
}
static void dlg_hist_show(dlg_hist *h, const char *name)
{
    qsort(h->b, (size_t)h->n, sizeof *h->b, dlg_bucket_cmp);
    printf("census dlg: %s (value=count):", name);
    for (int i = 0; i < h->n; i++) { printf(" %ld=%lu", h->b[i].value, h->b[i].count); }
    if (h->over) { printf(" (+%lu beyond %d distinct)", h->over, DLG_HIST_CAP); }
    printf("\n");
}

typedef struct {
    arc_vfs *vfs;
    /* §16/1: file + entry counts, size + per-file entry-count ranges */
    unsigned long files, parse_fail, entries;
    unsigned long epf_min, epf_max; int epf_seen;                  /* entries/file */
    unsigned long sz_min, sz_max; unsigned long long sz_total; int sz_seen;
    long num_min, num_max; int seen;
    size_t max_field_len;
    /* §16/2: field count per entry line (7 vs extras), widest record. plus the
     * RAW brace-token histogram over every candidate line (incl. short records
     * the reader skips — the only place a ≠7-field line can surface). */
    unsigned long lines_7, lines_extra; unsigned max_extra;
    unsigned long cand_lines;
    dlg_hist brace_hist;                                          /* tokens/line  */
    /* §16/3: NPC-vs-PC split + positive-iq distribution. neg_iq is reported, not
     * interpreted: iq>0 is a PC option, iq==0 an NPC line (§4); iq<0 is neither
     * a spec-defined class nor part of the positive-iq histogram. */
    unsigned long npc_lines, pc_options, neg_iq_lines;
    dlg_hist iq_hist;                                              /* iq>0 values  */
    /* §16/5 (counts only; the identifier census is B-069): gate presence */
    unsigned long with_conditions, with_actions;
    /* §16/6: gender column — NPC empty vs text, PC-option gate values */
    unsigned long npc_gender_empty, npc_gender_text;
    dlg_hist gender_hist;                                          /* PC options   */
    /* §16/4 (structural only; the grouping RULE is UNVERIFIED -> B-069): does a
     * PC option's response target resolve to an entry num in the same file? */
    unsigned long resp_end, resp_jump, resp_resolved, resp_dangling;
    /* §16/9: high (>=0x80) byte count + distinct high-byte set over the corpus */
    unsigned long long high_bytes; unsigned char high_seen[128];
} dlg_census;

/* §16/2 raw field-count pass. The reader SILENTLY SKIPS short records (a
 * candidate line with fewer than seven brace tokens, dlg.c SL_SKIP), so the
 * parsed lines_7/lines_extra split can never show a line with < 7 fields. This
 * counts brace tokens on every CANDIDATE line (first non-space char '{', not a
 * '/' comment — mirroring dlg.c is_skippable) directly from the bytes, before
 * the parser's accept/skip filter, so short records surface in the histogram.
 * Counts only; no field bytes are recorded (LEGAL §3). */
static void census_brace_counts(dlg_census *c, const char *buf, size_t len)
{
    const char *p = buf, *fileend = buf + len;
    while (p < fileend) {
        const char *nl = memchr(p, '\n', (size_t)(fileend - p));
        const char *lineend = nl ? nl : fileend;
        const char *q = p;
        while (q < lineend && (*q == ' ' || *q == '\t' || *q == '\r')) { q++; }
        if (q < lineend && *q == '{') {               /* a candidate entry line  */
            unsigned tokens = 0;
            while (q < lineend) {
                while (q < lineend && *q != '{') { q++; }
                if (q >= lineend) { break; }
                const char *cl = ++q;                 /* past '{'                 */
                while (cl < lineend && *cl != '}') { cl++; }
                if (cl >= lineend) { break; }          /* unterminated: stop here */
                tokens++;
                q = cl + 1;
            }
            c->cand_lines++;
            dlg_hist_add(&c->brace_hist, (long)tokens);
        }
        if (!nl) { break; }
        p = nl + 1;
    }
}

static int census_dlg_cb(const char *path, void *user)
{
    dlg_census *c = user;
    c->files++;
    size_t len = 0;
    char err[256];
    void *buf = arc_vfs_read(c->vfs, path, &len, err, sizeof err);
    if (!buf) { c->parse_fail++; return 0; }

    /* §16/9 encoding: count high bytes without recording their surrounding text. */
    const unsigned char *bytes = buf;
    for (size_t i = 0; i < len; i++) {
        if (bytes[i] >= 0x80) { c->high_bytes++; c->high_seen[bytes[i] - 0x80] = 1; }
    }

    arc_dlg *d = NULL;
    int rc = arc_dlg_parse((const char *)buf, len, &d);
    if (rc != ARC_DLG_OK) {
        free(buf);
        c->parse_fail++;
        return 0;
    }
    /* §16/2: raw brace-token histogram over the candidate lines of this (parsed)
     * file — surfaces short records the reader drops. Done before free(buf). */
    census_brace_counts(c, (const char *)buf, len);
    free(buf);

    size_t fm = arc_dlg_max_field_len(d);
    if (fm > c->max_field_len) { c->max_field_len = fm; }

    size_t n = arc_dlg_count(d);
    c->entries += (unsigned long)n;
    if (!c->epf_seen || (unsigned long)n < c->epf_min) { c->epf_min = (unsigned long)n; }
    if (!c->epf_seen || (unsigned long)n > c->epf_max) { c->epf_max = (unsigned long)n; }
    c->epf_seen = 1;
    if (!c->sz_seen || len < c->sz_min) { c->sz_min = len; }
    if (!c->sz_seen || len > c->sz_max) { c->sz_max = len; }
    c->sz_seen = 1; c->sz_total += (unsigned long long)len;

    for (size_t i = 0; i < n; i++) {
        const arc_dlg_entry *e = arc_dlg_at(d, i);
        if (!c->seen || e->num < c->num_min) { c->num_min = e->num; }
        if (!c->seen || e->num > c->num_max) { c->num_max = e->num; }
        c->seen = 1;

        if (e->extra_count) {
            c->lines_extra++;
            if (e->extra_count > c->max_extra) { c->max_extra = e->extra_count; }
        } else { c->lines_7++; }

        if (e->iq == 0) {
            c->npc_lines++;
            if (e->gender_str_len) { c->npc_gender_text++; } else { c->npc_gender_empty++; }
        } else if (e->iq < 0) {
            /* Not a spec-defined class (§4: NPC iq==0, PC option iq>0). Counted
             * separately and NOT added to the positive-iq histogram — low-INT
             * semantics stay UNVERIFIED -> B-069. */
            c->neg_iq_lines++;
        } else {
            c->pc_options++;
            dlg_hist_add(&c->iq_hist, e->iq);
            dlg_hist_add(&c->gender_hist, e->gender);
            /* response target: 0 ends; else does it resolve to a num in-file? */
            if (e->response_val == 0) { c->resp_end++; }
            else {
                c->resp_jump++;
                if (arc_dlg_find(d, e->response_val)) { c->resp_resolved++; }
                else { c->resp_dangling++; }
            }
        }
        if (e->conditions_len > 0) { c->with_conditions++; }
        if (e->actions_len > 0)    { c->with_actions++; }
    }
    arc_dlg_free(d);
    return 0;
}

static int census_dlg(arc_vfs *v)
{
    dlg_census c;
    memset(&c, 0, sizeof c);
    c.vfs = v;
    arc_vfs_enumerate(v, "*.dlg", census_dlg_cb, &c);

    /* §16/1 file + entry counts, size distribution. */
    printf("census dlg: files=%lu parse_fail=%lu entries=%lu\n",
           c.files, c.parse_fail, c.entries);
    if (c.epf_seen) {
        printf("census dlg: entries_per_file min=%lu max=%lu\n", c.epf_min, c.epf_max);
    }
    if (c.sz_seen) {
        unsigned long parsed = c.files - c.parse_fail;
        printf("census dlg: size bytes min=%lu max=%lu mean=%.0f\n",
               c.sz_min, c.sz_max, parsed ? (double)c.sz_total / (double)parsed : 0.0);
    }
    if (c.seen) { printf("census dlg: num min=%ld max=%ld\n", c.num_min, c.num_max); }
    printf("census dlg: max_field_len=%zu\n", c.max_field_len);

    /* §16/2 field count per line (resolves the "more than seven fields?" test).
     * lines_7/lines_extra are the ACCEPTED entries; the brace histogram is the
     * RAW count over all candidate lines, so short (< 7 field) records show up. */
    printf("census dlg: field_count lines_7=%lu lines_with_extra=%lu max_extra_fields=%u\n",
           c.lines_7, c.lines_extra, c.max_extra);
    printf("census dlg: candidate_lines=%lu\n", c.cand_lines);
    dlg_hist_show(&c.brace_hist, "brace_tokens_per_candidate_line");

    /* §16/3 NPC-vs-PC split + the positive-iq distribution. neg_iq_lines are
     * reported but not interpreted (§4/§5.1 low-INT handling stays B-069). */
    printf("census dlg: npc_lines=%lu pc_options=%lu neg_iq_lines=%lu\n",
           c.npc_lines, c.pc_options, c.neg_iq_lines);
    dlg_hist_show(&c.iq_hist, "pc_option_iq");

    /* §16/5 (counts only — the DSL identifier census stays B-069). */
    printf("census dlg: with_conditions=%lu with_actions=%lu\n",
           c.with_conditions, c.with_actions);

    /* §16/6 gender column. */
    printf("census dlg: npc_gender_empty=%lu npc_gender_text=%lu\n",
           c.npc_gender_empty, c.npc_gender_text);
    dlg_hist_show(&c.gender_hist, "pc_option_gender");

    /* §16/4 structural reply evidence (the grouping RULE is UNVERIFIED -> B-069). */
    printf("census dlg: response end=%lu jump=%lu resolved_in_file=%lu dangling=%lu\n",
           c.resp_end, c.resp_jump, c.resp_resolved, c.resp_dangling);

    /* §16/9 encoding (counts only). */
    unsigned distinct_high = 0;
    for (int i = 0; i < 128; i++) { distinct_high += c.high_seen[i]; }
    printf("census dlg: high_bytes=%llu distinct_high_bytes=%u\n",
           c.high_bytes, distinct_high);

    printf("census dlg: (scr-to-dlg link resolution [section 16.8] + the mes link "
           "[section 16.7] need the Dialog operand signature and mes pairing -> B-069)\n");
    return 0;   /* parse failures are data facts, not a tool error */
}

/* ---- census scrvfs (B-065d followup: the store path over a real install) ---- */
/* Exercises the B-065d load-by-number pipeline exactly the way the engine will:
 * builds the number -> resolved-VFS-path index over the whole install, then
 * fetches EVERY indexed .scr/.dlg BY NUMBER through arc_scr_store/arc_dlg_store
 * and the SHARED decoded-asset LRU (arc_cache) — twice, so pass 0 decodes
 * (misses) and pass 1 is served from residency (hits; a released entry stays
 * cached until budget pressure evicts it). Output is aggregate counters only:
 * index shape (distinct/dup/no-number), fetch outcomes, per-tag LRU counters
 * and parsed-table entry stats — no paths, names, bytes or operand values
 * (LEGAL §3/§6). Load failures are data facts, never a tool error. */
static int census_scrvfs(arc_vfs *v)
{
    arc_cache *cache = arc_cache_new(ARC_CACHE_DEFAULT_BUDGET, NULL);
    if (!cache) { fprintf(stderr, "census scrvfs: out of memory\n"); return 1; }
    arc_scr_store *ss = arc_scr_store_new(v, cache);
    arc_dlg_store *ds = arc_dlg_store_new(v, cache);
    if (!ss || !ds) {
        fprintf(stderr, "census scrvfs: store allocation failed\n");
        arc_scr_store_free(ss);
        arc_dlg_store_free(ds);
        arc_cache_free(cache);
        return 1;
    }

    /* Parsed-table entry stats are taken on pass 0 only, so every distinct
     * table is counted exactly once (min/max would be pass-invariant anyway). */
    int32_t  se_min = 0, se_max = 0;
    uint64_t se_sum = 0, se_ok = 0;
    size_t   de_min = 0, de_max = 0;
    uint64_t de_sum = 0, de_ok = 0;

    for (int pass = 0; pass < 2; pass++) {
        size_t n = arc_scr_store_indexed(ss);
        for (size_t i = 0; i < n; i++) {
            arc_cache_entry *e = NULL;
            if (arc_scr_store_fetch(ss, arc_scr_store_number_at(ss, i), &e)
                    != ARC_SCRVFS_OK) {
                continue;   /* ENOENT impossible here; LOAD_FAIL is a data fact */
            }
            if (pass == 0) {
                int32_t ne = arc_scr_num_entries(arc_scr_store_script(e));
                if (!se_ok || ne < se_min) { se_min = ne; }
                if (!se_ok || ne > se_max) { se_max = ne; }
                se_sum += (uint64_t)(ne > 0 ? ne : 0);
                se_ok++;
            }
            arc_scr_store_release(ss, e);
        }
        n = arc_dlg_store_indexed(ds);
        for (size_t i = 0; i < n; i++) {
            arc_cache_entry *e = NULL;
            if (arc_dlg_store_fetch(ds, arc_dlg_store_number_at(ds, i), &e)
                    != ARC_SCRVFS_OK) {
                continue;
            }
            if (pass == 0) {
                size_t ne = arc_dlg_count(arc_dlg_store_dialog(e));
                if (!de_ok || ne < de_min) { de_min = ne; }
                if (!de_ok || ne > de_max) { de_max = ne; }
                de_sum += (uint64_t)ne;
                de_ok++;
            }
            arc_dlg_store_release(ds, e);
        }
    }

    arc_scr_store_stats sst, dst;
    arc_scr_store_get_stats(ss, &sst);
    arc_dlg_store_get_stats(ds, &dst);
    arc_cache_stats cs;
    arc_cache_get_stats(cache, &cs);
    const arc_cache_tag_stats *ts = &cs.by_tag[ARC_CACHE_TAG_SCRIPT];
    const arc_cache_tag_stats *td = &cs.by_tag[ARC_CACHE_TAG_DIALOG];

    printf("census scrvfs: index scr numbers=%zu scr_duplicates=%zu scr_no_number=%zu "
           "dlg numbers=%zu dlg_duplicates=%zu dlg_no_number=%zu\n",
           sst.indexed, sst.duplicates, sst.no_number,
           dst.indexed, dst.duplicates, dst.no_number);
    printf("census scrvfs: fetch scr total=%llu ok=%llu enoent=%llu load_fails=%llu "
           "dlg total=%llu ok=%llu enoent=%llu load_fails=%llu\n",
           (unsigned long long)sst.fetches, (unsigned long long)sst.ok,
           (unsigned long long)sst.enoent, (unsigned long long)sst.load_fails,
           (unsigned long long)dst.fetches, (unsigned long long)dst.ok,
           (unsigned long long)dst.enoent, (unsigned long long)dst.load_fails);
    printf("census scrvfs: lru scr hits=%llu misses=%llu inserts=%llu evicts=%llu "
           "rejects=%llu load_fails=%llu bytes=%zu peak_bytes=%zu resident=%zu\n",
           (unsigned long long)ts->hits, (unsigned long long)ts->misses,
           (unsigned long long)ts->inserts, (unsigned long long)ts->evicts,
           (unsigned long long)ts->rejects, (unsigned long long)ts->load_fails,
           ts->bytes, ts->peak_bytes, ts->count);
    printf("census scrvfs: lru dlg hits=%llu misses=%llu inserts=%llu evicts=%llu "
           "rejects=%llu load_fails=%llu bytes=%zu peak_bytes=%zu resident=%zu\n",
           (unsigned long long)td->hits, (unsigned long long)td->misses,
           (unsigned long long)td->inserts, (unsigned long long)td->evicts,
           (unsigned long long)td->rejects, (unsigned long long)td->load_fails,
           td->bytes, td->peak_bytes, td->count);
    printf("census scrvfs: tables scr parsed=%llu entries_sum=%llu entries_min=%ld "
           "entries_max=%ld dlg parsed=%llu entries_sum=%llu entries_min=%zu "
           "entries_max=%zu\n",
           (unsigned long long)se_ok, (unsigned long long)se_sum,
           (long)se_min, (long)se_max,
           (unsigned long long)de_ok, (unsigned long long)de_sum,
           de_min, de_max);

    arc_scr_store_free(ss);
    arc_dlg_store_free(ds);
    arc_cache_free(cache);
    return 0;
}

/* ---- census probe-scrlink (SA-06 §14 checks 7/8, B-089) ---- */
typedef struct {
    arc_vfs           *v;
    arc_scrlink_state *st;
} probe_scrlink_ctx;

static int cb_probe_scrlink_scr(const char *path, void *user)
{
    probe_scrlink_ctx *cx = user;
    int32_t id = 0;
    if (arc_scrlink_parse_scr_id(path, &id)) {
        arc_scrlink_add_resolved_script(cx->st, id);
    }
    return 0;
}

static int cb_probe_scrlink_pro(const char *path, void *user)
{
    probe_scrlink_ctx *cx = user;
    size_t len = 0;
    char err[256];
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    arc_pro *p = NULL;
    arc_pro_parse(buf, len, NULL, NULL, &p);
    arc_obj fallback;
    const arc_obj *o = NULL;
    if (p) {
        o = arc_pro_obj(p);
    } else {
        memset(&fallback, 0, sizeof fallback);
        fallback.outcome = ARC_PRO_BAD_HEADER;
        o = &fallback;
    }
    arc_scrlink_add_object(cx->st, ARC_SCRLINK_CONTAINER_PRO, o, buf, len);
    arc_pro_free(p);
    free(buf);
    return 0;
}

static int cb_probe_scrlink_mob(const char *path, void *user)
{
    probe_scrlink_ctx *cx = user;
    size_t len = 0;
    char err[256];
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    static const uint32_t accept_mob[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
    arc_obj o;
    arc_obj_parse(buf, len, 0, accept_mob, 2, NULL, NULL, &o);
    arc_scrlink_add_object(cx->st, ARC_SCRLINK_CONTAINER_MOB, &o, buf, len);
    free(buf);
    return 0;
}

static int cb_probe_scrlink_sec(const char *path, void *user)
{
    probe_scrlink_ctx *cx = user;
    size_t len = 0;
    char err[256];
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    arc_sec *s = NULL;
    arc_sec_parse(buf, len, NULL, NULL, &s);
    if (s) {
        size_t count = arc_sec_object_count(s);
        size_t slen = 0;
        const uint8_t *sbytes = arc_sec_bytes(s, &slen);
        for (size_t i = 0; i < count; i++) {
            arc_obj o;
            arc_sec_object_at(s, i, &o);
            arc_scrlink_add_object(cx->st, ARC_SCRLINK_CONTAINER_SEC, &o, sbytes, slen);
        }
        arc_sec_free(s);
    }
    free(buf);
    return 0;
}

static int census_probe_scrlink(arc_vfs *v)
{
    arc_scrlink_state st;
    arc_scrlink_init(&st);
    probe_scrlink_ctx cx = { v, &st };

    arc_vfs_enumerate(v, "*.scr", cb_probe_scrlink_scr, &cx);
    arc_scrlink_sort_resolved_scripts(&st);

    arc_vfs_enumerate(v, "*.pro", cb_probe_scrlink_pro, &cx);
    arc_vfs_enumerate(v, "*.mob", cb_probe_scrlink_mob, &cx);
    arc_vfs_enumerate(v, "*.sec", cb_probe_scrlink_sec, &cx);

    arc_scrlink_print(&st, stdout);
    arc_scrlink_free(&st);
    return 0;
}

/* ---- census probe-objfail (SA-04/SA-05 B-091 diagnostic probe) ---- */
typedef struct {
    arc_vfs           *v;
    arc_objfail_state *st;
} probe_objfail_ctx;

static int cb_probe_objfail_pro(const char *path, void *user)
{
    probe_objfail_ctx *cx = user;
    size_t len = 0;
    char err[256];
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    arc_pro *p = NULL;
    arc_pro_parse(buf, len, NULL, NULL, &p);
    arc_obj fallback;
    const arc_obj *o = NULL;
    if (p) {
        o = arc_pro_obj(p);
    } else {
        memset(&fallback, 0, sizeof fallback);
        fallback.outcome = ARC_PRO_BAD_HEADER;
        o = &fallback;
    }
    arc_objfail_add_object(cx->st, ARC_OBJFAIL_CONTAINER_PRO, o, len);
    arc_pro_free(p);
    free(buf);
    return 0;
}

static int cb_probe_objfail_mob(const char *path, void *user)
{
    probe_objfail_ctx *cx = user;
    size_t len = 0;
    char err[256];
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    static const uint32_t accept_mob[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
    arc_obj o;
    arc_obj_parse(buf, len, 0, accept_mob, 2, NULL, NULL, &o);
    arc_objfail_add_object(cx->st, ARC_OBJFAIL_CONTAINER_MOB, &o, len);
    free(buf);
    return 0;
}

static int cb_probe_objfail_sec(const char *path, void *user)
{
    probe_objfail_ctx *cx = user;
    size_t len = 0;
    char err[256];
    uint8_t *buf = arc_vfs_read(cx->v, path, &len, err, sizeof err);
    if (!buf) { return 0; }
    arc_sec *s = NULL;
    arc_sec_parse(buf, len, NULL, NULL, &s);
    if (s) {
        size_t count = arc_sec_object_count(s);
        for (size_t i = 0; i < count; i++) {
            arc_obj o;
            arc_sec_object_at(s, i, &o);
            arc_objfail_add_object(cx->st, ARC_OBJFAIL_CONTAINER_SEC, &o, 0);
        }
        arc_sec_free(s);
    }
    free(buf);
    return 0;
}

static int census_probe_objfail(arc_vfs *v)
{
    arc_objfail_state st;
    arc_objfail_init(&st);
    probe_objfail_ctx cx = { v, &st };

    arc_vfs_enumerate(v, "*.pro", cb_probe_objfail_pro, &cx);
    arc_vfs_enumerate(v, "*.mob", cb_probe_objfail_mob, &cx);
    arc_vfs_enumerate(v, "*.sec", cb_probe_objfail_sec, &cx);

    arc_objfail_print(&st, stdout);
    arc_objfail_free(&st);
    return 0;
}

static int do_census(const char *kind, const char *dir)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
    if (!v) {
        if (strcmp(err, "install dir not found") == 0) {
            fprintf(stderr, "arcport-fmt: invalid install directory\n");
        } else {
            fprintf(stderr, "arcport-fmt: install could not be indexed\n");
        }
        return 1;
    }
    int rc;
    if      (strcmp(kind, "sec") == 0) { rc = census_sec(v); }
    else if (strcmp(kind, "mob") == 0) { rc = census_mob(v); }
    else if (strcmp(kind, "map") == 0) { rc = census_map(v); }
    else if (strcmp(kind, "scr") == 0) { rc = census_scr(v); }
    else if (strcmp(kind, "dlg") == 0) { rc = census_dlg(v); }
    else if (strcmp(kind, "scrvfs") == 0) { rc = census_scrvfs(v); }
    else if (strcmp(kind, "save") == 0) { rc = census_save(v); }
    else if (strcmp(kind, "probe-scrlink") == 0) { rc = census_probe_scrlink(v); }
    else if (strcmp(kind, "probe-objfail") == 0) { rc = census_probe_objfail(v); }
    else if (strcmp(kind, "mapload") == 0) { rc = census_mapload(v); }
    else if (strcmp(kind, "tilebits") == 0) { rc = census_tilebits(v); }
    else if (strcmp(kind, "objart") == 0) { rc = census_objart(v); }
    else { arc_vfs_close(v); return usage(); }
    arc_vfs_close(v);
    return rc;
}

static int parse_index(const char *s, size_t *out)
{
    if (!s || !*s) { return -1; }
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') { return -1; }
    }
    char *end = NULL;
    errno = 0;
    unsigned long long val = strtoull(s, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' || end == s) {
        return -1;
    }
    if (val > (unsigned long long)SIZE_MAX) {
        return -1;
    }
    *out = (size_t)val;
    return 0;
}

static int parse_center(const char *s, int *tx_out, int *ty_out)
{
    if (!s || !*s || !tx_out || !ty_out) { return -1; }
    if (*s < '0' || *s > '9') { return -1; }
    char *end = NULL;
    errno = 0;
    long x = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != ',' || x < 0 || x > 0x3FFFFFFFL) {
        return -1;
    }
    const char *next = end + 1;
    if (*next < '0' || *next > '9') { return -1; }
    errno = 0;
    long y = strtol(next, &end, 10);
    if (errno != 0 || end == next || *end != '\0' || y < 0 || y > 0x3FFFFFFFL) {
        return -1;
    }
    *tx_out = (int)x;
    *ty_out = (int)y;
    return 0;
}

static int parse_size(const char *s, int *w_out, int *h_out)
{
    if (!s || !*s || !w_out || !h_out) { return -1; }
    if (*s < '0' || *s > '9') { return -1; }
    char *end = NULL;
    errno = 0;
    long w = strtol(s, &end, 10);
    if (errno != 0 || end == s || (*end != 'x' && *end != 'X') || w < 1 || w > 8192) {
        return -1;
    }
    const char *next = end + 1;
    if (*next < '0' || *next > '9') { return -1; }
    errno = 0;
    long h = strtol(next, &end, 10);
    if (errno != 0 || end == next || *end != '\0' || h < 1 || h > 8192) {
        return -1;
    }

    int64_t span_x = ((int64_t)w + 79) / 80;
    int64_t span_y = ((int64_t)h + 39) / 40;
    int64_t radius = span_x + span_y + 4;
    int64_t view_tiles = radius * 2;
    if (view_tiles < 32) { view_tiles = 32; }
    uint64_t max_sec = ((uint64_t)view_tiles + 62) / 64 + 1;
    uint64_t max_sectors = max_sec * max_sec;
    if (max_sectors > ARC_MAP_MAX_LIVE_SECTORS) {
        return -2;
    }

    *w_out = (int)w;
    *h_out = (int)h;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) { return usage(); }

    if (strcmp(argv[1], "render") == 0) {
        if (argc < 3) { return usage(); }
        const char *dir = argv[2];
        arc_render_opts opts;
        memset(&opts, 0, sizeof opts);
        int has_index = 0;

        for (int i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--map-index") == 0 && i + 1 < argc) {
                if (parse_index(argv[++i], &opts.map_index) != 0) {
                    fprintf(stderr, "arcport-fmt: invalid --map-index value\n");
                    return 2;
                }
                has_index = 1;
            } else if (strcmp(argv[i], "--center") == 0 && i + 1 < argc) {
                if (parse_center(argv[++i], &opts.center_tx, &opts.center_ty) != 0) {
                    fprintf(stderr, "arcport-fmt: invalid --center format (expect non-negative tx,ty)\n");
                    return 2;
                }
                opts.has_center = 1;
            } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
                int s_rc = parse_size(argv[++i], &opts.surf_w, &opts.surf_h);
                if (s_rc == -2) {
                    fprintf(stderr, "arcport-fmt: --size exceeds live-sector capacity\n");
                    return 2;
                } else if (s_rc != 0) {
                    fprintf(stderr, "arcport-fmt: invalid --size format (expect WxH with 1..8192 per side)\n");
                    return 2;
                }
            } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
                opts.out_png = argv[++i];
            } else if (strcmp(argv[i], "--objects") == 0) {
                opts.include_objects = 1;
            } else {
                return usage();
            }
        }

        if (!has_index) {
            fprintf(stderr, "arcport-fmt: --map-index N is required for render\n");
            return 2;
        }

        char err[256];
        arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
        if (!v) {
            if (strcmp(err, "install dir not found") == 0) {
                fprintf(stderr, "arcport-fmt: invalid install directory\n");
            } else {
                fprintf(stderr, "arcport-fmt: install could not be indexed\n");
            }
            return 1;
        }
        int rc = arc_fmt_cmd_render(v, &opts);
        arc_vfs_close(v);
        return rc;
    }

    if (strcmp(argv[1], "census") == 0) {
        /* SEC/MOB/map (SA-05/SA-10), scr/dlg (SA-06) and save (SA-17) censuses
         * live in this TU (they need the sector/script/save readers); the
         * ART/MES/PRO/all aggregate census (B-054) lives in census.c. `all`
         * stays art|mes|pro only — sec/mob/map/scr/dlg/save are separate
         * explicit subcommands. */
        const char *k = argc > 2 ? argv[2] : "";
        if (strcmp(k, "render") == 0) {
            int include_objects = 0;
            const char *dir = NULL;
            for (int i = 3; i < argc; i++) {
                if (strcmp(argv[i], "--objects") == 0) {
                    include_objects = 1;
                } else if (!dir) {
                    dir = argv[i];
                } else {
                    return usage();
                }
            }
            if (!dir) { return usage(); }
            char err[256];
            arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
            if (!v) {
                if (strcmp(err, "install dir not found") == 0) {
                    fprintf(stderr, "arcport-fmt: invalid install directory\n");
                } else {
                    fprintf(stderr, "arcport-fmt: install could not be indexed\n");
                }
                return 1;
            }
            int rc = arc_fmt_census_render_ex(v, include_objects);
            arc_vfs_close(v);
            return rc;
        }
        if (strcmp(k, "sec") == 0 || strcmp(k, "mob") == 0 || strcmp(k, "map") == 0 ||
            strcmp(k, "scr") == 0 || strcmp(k, "dlg") == 0 || strcmp(k, "save") == 0 ||
            strcmp(k, "scrvfs") == 0 ||
            strcmp(k, "probe-scrlink") == 0 || strcmp(k, "probe-objfail") == 0 ||
            strcmp(k, "mapload") == 0 || strcmp(k, "tilebits") == 0 || strcmp(k, "objart") == 0) {
            if (argc != 4) { return usage(); }
            return do_census(k, argv[3]);
        }
        return arc_fmt_census(argc, argv);
    }

    if (argc != 5) { return usage(); }
    const char *cmd = argv[1], *kind = argv[2], *dir = argv[3], *path = argv[4];
    int dump;
    if      (strcmp(cmd, "info") == 0) { dump = 0; }
    else if (strcmp(cmd, "dump") == 0) { dump = 1; }
    else { return usage(); }

    size_t len = 0;
    uint8_t *buf = slurp(dir, path, &len);
    if (!buf) { return 1; }

    int rc;
    if      (strcmp(kind, "art") == 0)     { rc = do_art(buf, len, dump); }
    else if (strcmp(kind, "mes") == 0)     { rc = do_mes(buf, len, dump); }
    else if (strcmp(kind, "pro") == 0)     { rc = do_pro(buf, len, dump); }
    else if (strcmp(kind, "mob") == 0)     { rc = do_mob(buf, len, dump); }
    else if (strcmp(kind, "sec") == 0)     { rc = do_sec(buf, len, dump); }
    else if (strcmp(kind, "terrain") == 0) { rc = do_terrain(buf, len, path, dump); }
    else if (strcmp(kind, "scr") == 0)     { rc = do_scr(buf, len, dump); }
    else if (strcmp(kind, "bik") == 0)     { rc = do_bik(buf, len, dump); }
    else { free(buf); return usage(); }

    free(buf);
    return rc;
}
