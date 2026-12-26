/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-17 save-game container reader (docs/spec/fmt-save.md), B-085.
 *
 * A saved game is a "slot" of four side-by-side files that share a stem
 * (fmt-save.md §0): a `.tfai` index tree (names + sizes + nesting, no magic),
 * a `.tfaf` data blob (payload bytes back-to-back in the index's depth-first
 * order), a `.gsi` load-menu header card, and a `.bmp` thumbnail (not modelled).
 * This library parses the firm-from-ArcNET container pieces into a read-only,
 * integer-only, bounds-checked in-memory model and reuses the SA-04/SA-05 object
 * codec (object.c) for the saved object bodies, exactly as the other src/fmt
 * readers do (D-044): buffer-based, error codes not aborts, no FPU on the load
 * path, unknown/Raw payloads preserved verbatim.
 *
 * Scope (this PR, B-085): the `.tfai` typed-entry tree + offset computation
 * (§2/§3), the `.tfaf` integrity check + payload extraction (§3), the `.gsi`
 * header (§4), payload classification by virtual path (§5), the `mobile.md`
 * static-diff record framing (§6.2), the `mobile.mdy` dynamic-object stream
 * (§6.3), the `data.sav` INT32[4] row view + `data2.sav` state/id pair table
 * (§7), and the `coop.sav` port sidecar (§11). The per-map builder, the GUID dat
 * (§8), and the Anim.dat/TimeEvent.dat layouts (§6.4) stay opaque/verbatim and
 * are deferred to B-070's byte-truth (see fmt-save.md §17). Every unverified fact
 * sits behind a named constant/helper citing its spike id.
 *
 * All integers little-endian (§0). */
#ifndef ARCPORT_FMT_SAVE_H
#define ARCPORT_FMT_SAVE_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/object.h"   /* shared SA-04 object codec + arc_pro_* types */

/* ======================================================================== *
 * §2 The `.tfai` index — a typed-entry directory tree
 * ======================================================================== */

/* Entry type tag (fmt-save.md §2, ArcNET TfaiEntryType). The 4-byte u32 value. */
typedef enum {
    ARC_TFAI_FILE   = 0,   /* i32 name_len, name, i32 size (payload bytes)       */
    ARC_TFAI_DIR    = 1,   /* i32 name_len, name, child entries, EndOfDirectory  */
    ARC_TFAI_DIREND = 2,   /* closes the nearest open Directory                  */
    ARC_TFAI_EOF    = 3,   /* ends the stream                                    */
} arc_tfai_tag;

/* One parsed index entry (in stream order). `name`/`path` are owned,
 * NUL-terminated. For FILE entries `size`/`offset` locate the payload in the
 * `.tfaf`; `path` is the '/'-joined full virtual path (§2 keys classification on
 * it). For DIR entries only `name`/`depth` are meaningful; DIREND/EOF carry
 * only the tag + depth. */
typedef struct {
    arc_tfai_tag tag;
    char        *name;        /* FILE/DIR segment; NULL for DIREND/EOF          */
    uint32_t     name_len;    /* byte length of `name`                          */
    int32_t      size;        /* FILE: payload byte count in the .tfaf          */
    uint64_t     offset;      /* FILE: running-sum offset into the .tfaf (§2.2) */
    char        *path;        /* FILE: full virtual path; NULL otherwise        */
    unsigned     depth;       /* nesting depth (0 at the top level)             */
} arc_tfai_entry;

typedef struct arc_tfai arc_tfai;

/* Parse a whole `.tfai` buffer into the tree. Returns ARC_FMT_OK on a clean
 * stream that ends at EndOfFile with balanced Directory/EndOfDirectory; a
 * negative ARC_FMT_E* otherwise (ETRUNC mid-stream, ERANGE on a bad tag /
 * negative length / offset overflow). *out is set on every non-EINVAL/ENOMEM
 * outcome (so a caller can inspect a partial tree) and must be freed. */
int  arc_tfai_parse(const uint8_t *buf, size_t len, arc_tfai **out);
void arc_tfai_free(arc_tfai *ix);

/* All entries in stream order (FILE + DIR + DIREND + EOF). */
size_t                arc_tfai_entry_count(const arc_tfai *ix);
const arc_tfai_entry *arc_tfai_entry_at(const arc_tfai *ix, size_t i);
/* FILE entries only, in depth-first order (the .tfaf payload order). */
size_t                arc_tfai_file_count(const arc_tfai *ix);
const arc_tfai_entry *arc_tfai_file_at(const arc_tfai *ix, size_t i);
/* Σ of all FILE sizes = the required `.tfaf` length (§3 integrity invariant). */
uint64_t              arc_tfai_total_size(const arc_tfai *ix);
/* Trailing unparsed bytes after EndOfFile (§2, not round-tripped by arc_tfai_write). */
size_t                arc_tfai_trailing_bytes(const arc_tfai *ix);

/* Re-emit the index byte-for-byte from the parsed stream (order-preserving, §3):
 * a fresh malloc'd buffer (caller frees). Lets a load->save reproduce the
 * `.tfai` exactly for untouched state (§10). Returns ARC_FMT_OK / E*. */
int arc_tfai_write(const arc_tfai *ix, uint8_t **out, size_t *out_len);

/* ======================================================================== *
 * §3 The `.tfaf` data blob
 * ======================================================================== */

/* Integrity: Σ(FILE.size) must equal the companion `.tfaf` length (§3). Returns
 * ARC_FMT_OK on a match, ARC_FMT_ETRUNC on a short/long blob (mismatched pair). */
int arc_tfaf_check(const arc_tfai *ix, size_t tfaf_len);

/* Zero-copy slice of one FILE payload from the `.tfaf` (no over-read). On
 * success the *ptr / *plen out-params point into `tfaf` for `file->size` bytes. ARC_FMT_E* if the
 * slice runs past the blob or `file` is not a FILE entry. */
int arc_tfaf_extract(const arc_tfai_entry *file, const uint8_t *tfaf,
                     size_t tfaf_len, const uint8_t **ptr, size_t *plen);

/* ======================================================================== *
 * §4 The `.gsi` header (load-menu card)
 * ======================================================================== */

/* A cp1252 length-prefixed string span INTO the caller's buffer (not owned, not
 * NUL-terminated); `len`==0 is the empty string. cp1252 may carry bytes > 0x7F
 * (§4) — the reader never rejects on that. */
typedef struct { const char *ptr; size_t len; } arc_gsi_str;

/* Decoded `.gsi` (zero-copy over the caller buffer; no free needed). Field order
 * is fixed (§4). `version_ok` records whether `version`==0 (the only value
 * ArcNET models — §16 check 3 / spike SV-GSI); a reader flags any other value
 * but still returns the parsed fields. */
typedef struct {
    int32_t     version;
    arc_gsi_str module_name;
    arc_gsi_str leader_name;
    int32_t     map_id;
    int32_t     game_time_days;
    int32_t     game_time_ms;
    int32_t     leader_portrait_id;
    int32_t     leader_level;
    int64_t     leader_loc;        /* packed tile key (Y<<32)|X (SA-05 §4.1)    */
    int32_t     story_state;
    arc_gsi_str display_name;
    int         version_ok;        /* version == ARC_GSI_VERSION                */
    size_t      consumed;          /* bytes read (== len on a clean header)     */
} arc_gsi;

#define ARC_GSI_VERSION 0          /* §4 field 1; the only value ArcNET observes */

/* Parse a `.gsi`. ARC_FMT_OK on a header that consumes the whole file with every
 * PString length in bounds; negative E* on truncation / a negative length. An
 * unexpected `version` is NOT an error (version_ok==0, spike SV-GSI). */
int arc_gsi_parse(const uint8_t *buf, size_t len, arc_gsi *out);

/* Unpack a `leader_loc` into sector-tile (x,y): x = low 32, y = high 32
 * (SA-05 §4.1, same 64-bit maths as the SEC key — integer only). */
void arc_gsi_loc_unpack(int64_t loc, uint32_t *x, uint32_t *y);

/* ======================================================================== *
 * §5 Payload classification by virtual path
 * ======================================================================== */

typedef enum {
    ARC_SAVE_MAPSTATE,   /* modules/<m>/maps/<map>/… (≥5 segs, seg0=modules,seg2=maps) */
    ARC_SAVE_MES,        /* path ends .mes (SA-03)                             */
    ARC_SAVE_TMF,        /* path ends .tmf (town-map fog)                      */
    ARC_SAVE_DATASAV,    /* basename == data.sav  (§7.1)                       */
    ARC_SAVE_DATA2SAV,   /* basename == data2.sav (§7.2)                       */
    ARC_SAVE_RAW,        /* anything else — kept verbatim (incl. coop.sav,     *
                          * Anim.dat, TimeEvent.dat, the GUID dat)             */
} arc_save_category;

/* Classify a FILE's full virtual path (§5). Case-insensitive on extensions and
 * on the data(2).sav basenames; '/' or '\\' separators. */
arc_save_category arc_save_classify(const char *path);

/* ======================================================================== *
 * §6.2 `mobile.md` — static diffs (one record per changed object)
 * ======================================================================== */

#define ARC_SAVE_MD_START 0x12344321u   /* per-record START sentinel (§6.2)     */
#define ARC_SAVE_MD_END   0x23455432u   /* per-record END sentinel   (§6.2)     */

/* One static-diff record. The object body is decoded through the shared SA-04
 * codec (the on-disk layout interposes START between the version dword and the
 * rest of the header, so the body is NOT a contiguous object on disk — see
 * save.c). Summary object fields are captured; raw body bytes stay available via
 * body_off/body_len into the owned copy (arc_save_md_bytes) for round-trip. */
typedef struct {
    arc_pro_objectid object_id;             /* 24-B diff-target GUID             */
    uint32_t         version;               /* object-header version (0x08/0x77) */
    uint32_t         object_type;
    int              is_prototype;
    int16_t          prop_collection_items;
    size_t           prop_count;
    arc_pro_outcome  obj_outcome;           /* the body decode outcome           */
    size_t           record_off, record_len;/* whole record span in the copy     */
    size_t           body_off, body_len;    /* mob_body span (after START) in copy*/
} arc_save_md_record;

typedef struct arc_save_md arc_save_md;

/* Parse all `mobile.md` records back-to-back. `resolver` may be NULL
 * (arc_pro_default_wire). ARC_FMT_OK iff every record validated both sentinels,
 * decoded its body cleanly and the stream ended exactly at EOF; otherwise a
 * negative E* with the records decoded so far retained (clean stop, never an
 * over-read — a bad END is an error, resync is spike SV-MD/B-070). */
int    arc_save_md_parse(const uint8_t *buf, size_t len,
                         arc_pro_wire_resolver resolver, void *user,
                         arc_save_md **out);
void   arc_save_md_free(arc_save_md *md);
size_t arc_save_md_count(const arc_save_md *md);
int    arc_save_md_ok(const arc_save_md *md);
size_t arc_save_md_consumed(const arc_save_md *md);
int    arc_save_md_record_at(const arc_save_md *md, size_t i, arc_save_md_record *rec);
const uint8_t *arc_save_md_bytes(const arc_save_md *md, size_t *len_out);

/* ======================================================================== *
 * §6.3 `mobile.mdy` — dynamic objects
 * ======================================================================== */

#define ARC_SAVE_MDY_SKIP 0xFFFFFFFFu   /* silently-skipped separator dword (§6.3) */
/* The V2 character-record 12-byte magic value is UNVERIFIED (spike SV-MDY /
 * B-070); the reader does NOT guess it. Instead, the first byte run that is not
 * a mob-object header (and is not a skip dword) is captured as the opaque
 * verbatim tail and parsing stops there — V2 SAR packet layout stays unmodelled
 * and the bytes round-trip untouched (§6.3 "kept as RawBytes … verbatim"). */

typedef struct arc_save_mdy arc_save_mdy;

/* Parse the dynamic-object stream: leading 0xFFFFFFFF dwords are skipped; each
 * contiguous mob record (version 0x08/0x77 + the same binary body as a `.mob`)
 * is decoded through the shared codec; the first non-mob record begins the
 * opaque verbatim tail (V2/unknown). ARC_FMT_OK iff all bytes were consumed as
 * clean mob records (no tail); otherwise a negative E* (a tail present yields
 * ARC_FMT_ECODEC — "parsed what we can, rest verbatim"). Records + tail retained. */
int    arc_save_mdy_parse(const uint8_t *buf, size_t len,
                          arc_pro_wire_resolver resolver, void *user,
                          arc_save_mdy **out);
void   arc_save_mdy_free(arc_save_mdy *mdy);
size_t arc_save_mdy_count(const arc_save_mdy *mdy);        /* mob records       */
size_t arc_save_mdy_skipped(const arc_save_mdy *mdy);      /* 0xFFFFFFFF skips  */
int    arc_save_mdy_object_at(const arc_save_mdy *mdy, size_t i, arc_obj *obj);
/* The opaque V2/unknown tail (verbatim). *len_out==0 when there is none. */
const uint8_t *arc_save_mdy_tail(const arc_save_mdy *mdy, size_t *len_out);
const uint8_t *arc_save_mdy_bytes(const arc_save_mdy *mdy, size_t *len_out);

/* ARC-33: WHY the verbatim tail exists — structural classification, never a
 * confirmation. A tail is only a *proven* party signal if its bytes positively
 * decode as V2 character records, which is impossible while the 12-byte magic
 * value is unknown (B-070): UNKNOWN means "V2-consistent structure, contents
 * unprovable", RESIDUE means "proven parser damage" (a mid-record break or a
 * remainder too short for the documented 12-byte magic). Consumers must stay
 * fail-closed on both classes. */
typedef enum {
    ARC_SAVE_MDY_TAIL_NONE    = 0, /* stream fully consumed — no tail           */
    ARC_SAVE_MDY_TAIL_UNKNOWN = 1, /* >= 12 B at a clean record boundary that no
                                      mob header starts: V2-consistent structure,
                                      magic unknown (B-070) — NOT a proof       */
    ARC_SAVE_MDY_TAIL_RESIDUE = 2  /* mid-record break (header matched, body
                                      failed) or < 12 B boundary remainder:
                                      proven truncation / undecodable body      */
} arc_save_mdy_tail_class;

arc_save_mdy_tail_class arc_save_mdy_tail_kind(const arc_save_mdy *mdy);

/* ======================================================================== *
 * §7 Global save tables
 * ======================================================================== */

/* §7.1 data.sav — a ≥8-byte header + a body of 16-byte INT32[4] rows, kept
 * verbatim (ArcNET pins only the row framing). Zero-copy view over the caller
 * buffer; the body row meanings are UNVERIFIED (spike SV-DATASAV / B-070). */
#define ARC_DATASAV_HEADER_MIN 8u   /* ≥8-byte leading header (§7.1; exact size  *
                                     * unverified → SV-DATASAV)                  */
typedef struct {
    const uint8_t *base;
    size_t   len;
    int32_t  header0, header1;   /* first two i32 of the header (likely         *
                                  * version?/row_count? — UNVERIFIED)           */
    size_t   row_count;          /* (len - 8) / 16                              */
    size_t   trailing;           /* (len - 8) % 16 (non-row remainder)          */
} arc_datasav;

int arc_datasav_open(const uint8_t *buf, size_t len, arc_datasav *out);
/* Read row i as four i32 lanes. ARC_FMT_ERANGE if i >= row_count. */
int arc_datasav_row(const arc_datasav *d, size_t i, int32_t lane[4]);

/* §7.2 data2.sav — an alternating table of i32 pairs [state, 50000+id], ≥32
 * pairs required (§7.2). Zero-copy view; pair semantics UNVERIFIED (SV-DATA2). */
#define ARC_DATA2_MIN_PAIRS 32u
#define ARC_DATA2_ID_BASE   50000   /* the keyed-id space base offset (§7.2)     */
typedef struct {
    const uint8_t *base;
    size_t   len;
    size_t   pair_count;    /* len / 8                                          */
    size_t   trailing;      /* len % 8 (unresolved bytes, preserved verbatim)   */
} arc_data2;
typedef struct { int32_t state; int32_t id; } arc_data2_pair;

/* ARC_FMT_OK iff ≥32 whole pairs decode; ARC_FMT_ETRUNC on fewer than 32 pairs. */
int arc_data2_open(const uint8_t *buf, size_t len, arc_data2 *out);
int arc_data2_pair_at(const arc_data2 *d, size_t i, arc_data2_pair *p);

/* ======================================================================== *
 * §11 Co-op sidecar (`coop.sav`, port-private Raw payload, D-060)
 * ======================================================================== */

/* 'C''O''O''P' in file order == the little-endian u32 0x504F4F43 (§11, pinned
 * as exact bytes so a reader and writer cannot disagree). */
#define ARC_COOP_SAV_MAGIC   0x504F4F43u
#define ARC_COOP_SAV_VERSION 1u
#define ARC_COOP_SAV_SIZE    12u   /* 4 magic + 4 version + enabled + slot + 2 rsvd */

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint8_t  coop_enabled;
    uint8_t  p2_slot_index;   /* P2's party-roster slot (positional, §11)        */
    uint8_t  reserved[2];
} arc_coop_sav;

/* Parse a `coop.sav` (§11). ARC_FMT_OK on the 12-byte layout with the exact
 * magic; ARC_FMT_EMAGIC on a wrong magic, ARC_FMT_ETRUNC if < 12 bytes. An
 * absent or coop_enabled==0 payload means single-player (caller's policy). */
int arc_coop_sav_parse(const uint8_t *buf, size_t len, arc_coop_sav *out);

#endif /* ARCPORT_FMT_SAVE_H */
