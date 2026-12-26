/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SEC sector reader (SA-05 §1-§5, docs/spec/fmt-mob-sec.md), B-011 / B-040.
 *
 * A `.sec` is a fixed block sequence with NO magic and NO leading version; a
 * version/"extensiveness" word after the roof block gates the later blocks, and
 * the object count is the LAST 4 bytes of the file. The reader owns a copy of
 * the decompressed bytes, parses the hard blocks (lights -> tiles -> roofs ->
 * version -> gated blocks), reads N from EOF-4, then scans the object list
 * forward, resynchronising over any inter-record padding (SA-05 §5 / MS-OBJPAD)
 * instead of aborting. Tiles and the blocked-tile bitmask are exposed as flat,
 * O(1) integer accessors (the renderer / pathing / co-op-leash hot path, D-040);
 * lights and objects are decoded lazily through accessors. In-sector objects use
 * the shared SA-04 codec (object.c) — no second object codec (SA-05 §0).
 *
 * Every spike (MS-*) is a runtime-tolerant branch: the documented form is parsed
 * and the alternative is counted/flagged, never crashed on. The 0xAA0003 block
 * uses its documented 24-byte size (MS-0003SIZE) but the whole-file accounting
 * is checked (arc_sec_accounting_ok) so B-061 sees how often that closes. */
#ifndef ARCPORT_FMT_SEC_H
#define ARCPORT_FMT_SEC_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/object.h"

#define ARC_SEC_SIDE            64u     /* tiles per sector edge                  */
#define ARC_SEC_TILES           4096u   /* 64*64                                  */
#define ARC_SEC_LIGHT_SIZE      48u     /* per-light record bytes (MS-LIGHT)      */
#define ARC_SEC_ROOF_ENTRIES    256u    /* 16x16 roof grid (u32 each)             */
#define ARC_SEC_BLOCKMASK_BYTES 512u    /* 4096 bits, 1 bit / tile                */
#define ARC_SEC_0003_SIZE       24u     /* documented townmap/sound size (MS-0003SIZE) */
#define ARC_SEC_TILESCRIPT_SIZE 24u     /* per tile-script node bytes (SA-05 §3.5) */
#define ARC_SEC_SECTORSCRIPT_SIZE 12u   /* ObjectScript (SA-05 §3.6)              */

/* Version / extensiveness word (SA-05 §3.4). */
#define ARC_SEC_VER_NO_INFO      0x00AA0000
#define ARC_SEC_VER_TILE_SCRIPTS 0x00AA0001
#define ARC_SEC_VER_ALL_SCRIPTS  0x00AA0002
#define ARC_SEC_VER_BASIC        0x00AA0003
#define ARC_SEC_VER_FULL         0x00AA0004

/* SectorLightFlags (SA-05 §3.1.1). */
#define ARC_SEC_LF_OFF       0x01u
#define ARC_SEC_LF_DARK      0x02u
#define ARC_SEC_LF_ANIMATING 0x04u
#define ARC_SEC_LF_INDOOR    0x08u
#define ARC_SEC_LF_OUTDOOR   0x10u

/* One decoded light record (SA-05 §3.1). Stored colour order on disk is R,B,G. */
typedef struct {
    int64_t  obj_handle;   /* -1 when standalone                                 */
    int64_t  tile_loc;     /* packed LOCATION (Y<<32)|X                          */
    int32_t  offset_x, offset_y;
    uint32_t flags;        /* SectorLightFlags                                   */
    uint32_t art_id;
    uint8_t  r, b, g;
    uint32_t tint_color;
    int32_t  palette;
    int32_t  reserved;
} arc_sec_light;

typedef enum {
    ARC_SEC_OK = 0,        /* hard blocks parsed; object list scanned            */
    ARC_SEC_TRUNCATED,     /* a hard block ran past EOF                           */
    ARC_SEC_BAD_VERSION,   /* version word outside 0xAA0000..0xAA0004            */
} arc_sec_outcome;

typedef struct arc_sec arc_sec;

/* Parse `buf`/`len`. `resolver` may be NULL (arc_pro_default_wire); it is also
 * used (and remembered) to re-parse objects in arc_sec_object_at. Returns
 * ARC_FMT_OK iff the hard blocks parsed cleanly; object-list anomalies (resync,
 * count mismatch, unknown-bit stops) are NOT fatal — they are counted/flagged
 * (arc_sec_resync_count / arc_sec_accounting_ok). A valid arc_sec is produced in
 * all non-EINVAL/ENOMEM cases. Free with arc_sec_free. */
int  arc_sec_parse(const uint8_t *buf, size_t len,
                   arc_pro_wire_resolver resolver, void *user, arc_sec **out);
void arc_sec_free(arc_sec *s);

arc_sec_outcome arc_sec_result(const arc_sec *s);
int32_t         arc_sec_version(const arc_sec *s);

/* Lights (SA-05 §3.1). */
uint32_t arc_sec_light_count(const arc_sec *s);
int      arc_sec_light_at(const arc_sec *s, uint32_t i, arc_sec_light *out);

/* Tiles (SA-05 §3.2): raw opaque u32 per tile, row-major i = ty*64+tx. Returns 0
 * for an out-of-range tile, or when the tile block was never reached/validated
 * (a truncated sector that stopped before §3.2 — check arc_sec_has_tiles so the
 * census does not count unrelated bytes as tile bits); layout unknown (MS-TILEBITS). */
int      arc_sec_has_tiles(const arc_sec *s);
uint32_t arc_sec_tile(const arc_sec *s, unsigned tx, unsigned ty);

/* Roofs (SA-05 §3.3). has_roofs == (flag == 0). roof(i) is the raw u32 entry. */
int      arc_sec_has_roofs(const arc_sec *s);
uint32_t arc_sec_roof(const arc_sec *s, unsigned i);  /* i in 0..255 */
/* Roof ArtID covering local tile (tx,ty) in 0..63 (4x4 tile cells -> 16x16 grid).
 * Returns 0xFFFFFFFFu when roofs are absent, (tx,ty) is out of bounds, or empty. */
uint32_t arc_sec_roof_at(const arc_sec *s, unsigned tx, unsigned ty);

/* Townmap / aptitude / light-scheme / sound metadata from block 0xAA0003 (SA-05 §3.7). */
typedef struct {
    int32_t  townmap_info;
    int32_t  aptitude_adj;
    int32_t  light_scheme_idx;
    uint32_t sound_flags;
    int32_t  music_scheme_idx;
    int32_t  ambient_scheme_idx;
} arc_sec_info;

int      arc_sec_get_info(const arc_sec *s, arc_sec_info *out);
/* --- ARC-13 (audit #12): kept script bodies (§3.5/§3.6) -------------------- */

/* One tile-script node (SA-05 §3.5, 24 bytes on disk). script_num == 0 means
 * the node carries no script (same empty rule as the ScriptArray element). */
typedef struct {
    uint32_t node_flags;      /* u32 nodeFlags                              */
    uint32_t tile_id;         /* u32 in-sector tile index 0..4095           */
    uint32_t script_flags;    /* u32 scriptFlags                            */
    uint32_t script_counters; /* u32 scriptCounters                         */
    int32_t  script_num;      /* i32 script number (0 = none)               */
    int32_t  next;            /* i32 next pointer (0 on disk)               */
} arc_sec_tile_script;

/* Sector script (SA-05 §3.6, 12-byte ObjectScript on disk). An all-zero
 * record (script_id == 0) means "no script" — returned as-is, the caller
 * applies the rule exactly like a ScriptArray element. */
typedef struct {
    uint32_t counters;        /* u32 scriptCounters                         */
    uint32_t flags;           /* i32 flags                                  */
    int32_t  script_id;       /* i32 script number (0 = none)               */
} arc_sec_object_script;

/* Tile-script node i (0 <= i < arc_sec_tile_script_count): the node BODY is
 * kept (ARC-13: previously the reader only counted the list and skipped the
 * bytes). ARC_FMT_ENOENT when the sector carries no §3.5 block,
 * ARC_FMT_EINVAL on a bad index, ARC_FMT_ETRUNC past the buffer. */
int arc_sec_tile_script_at(const arc_sec *s, uint32_t i, arc_sec_tile_script *out);

/* Sector-script body (ARC-13: kept instead of presence-only). ARC_FMT_ENOENT
 * when the sector carries no §3.6 block. */
int arc_sec_sector_script(const arc_sec *s, arc_sec_object_script *out);

/* Blocked-tile bitmask (SA-05 §3.8, version >= FULL): the pathing/leash input
 * (D-040). arc_sec_blocked returns 1 if tile (tx,ty) is blocked, 0 otherwise
 * (and 0 when the sector carries no mask — check arc_sec_has_blockmask). */
int arc_sec_has_blockmask(const arc_sec *s);
int arc_sec_blocked(const arc_sec *s, unsigned tx, unsigned ty);

/* Gated-block presence/counts (SA-05 §3.5-§3.7), for the census. */
int32_t arc_sec_tile_script_count(const arc_sec *s);
int     arc_sec_has_sector_script(const arc_sec *s);
int     arc_sec_has_block0003(const arc_sec *s);

/* Object list (SA-05 §5). declared = N read from EOF-4; object_count = how many
 * records the forward scan recovered — this INCLUDES partial/failed records
 * (a retail 0x08 header whose body stopped on an unknown bit / truncation, or an
 * arcanum-ce 0x77 artefact), which are kept (not dropped) so the census can flag
 * them (SA-05 §11 check 8). failed_object_count is how many of those were not a
 * clean decode; re-parse each with arc_sec_object_at to see its outcome. */
int32_t arc_sec_declared_object_count(const arc_sec *s);
size_t  arc_sec_object_count(const arc_sec *s);
size_t  arc_sec_failed_object_count(const arc_sec *s);
/* Re-parse discovered object i into *out (offsets into the owned copy). */
int     arc_sec_object_at(const arc_sec *s, size_t i, arc_obj *out);
/* The owned copy (so arc_obj prop offsets can be dereferenced). */
const uint8_t *arc_sec_bytes(const arc_sec *s, size_t *len_out);

/* Census aids (SA-05 §11). */
size_t arc_sec_resync_count(const arc_sec *s);   /* inter-object gaps bridged     */
size_t arc_sec_gap_bytes(const arc_sec *s);       /* total padding skipped         */
size_t arc_sec_unknown_bit_stops(const arc_sec *s);
int    arc_sec_accounting_ok(const arc_sec *s);   /* discovered == declared & packed */

#endif /* ARCPORT_FMT_SEC_H */
