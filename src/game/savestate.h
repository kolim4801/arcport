/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-17 save-game slot coordinator & order-preserving builder (B-128 / D-133).
 *
 * Coordinates full save slot operations across .gsi, .tfai, .tfaf, and
 * optional %s\%s-{GUID}.dat containers (docs/spec/fmt-save.md). Bridges global
 * tables (data.sav, data2.sav) to SA-14 quest state (game/quest.h),
 * worldmap travel state (worldmap.sav) to SA-18 (game/worldmap.h), and co-op
 * party ownership to SA-19 (coop/owned.h).
 *
 * Pure C11, integer-only (no float, D-025/D-026), bounds-checked (D-044),
 * zero memory leaks, and order-preserving for byte-identical round-trips.
 */
#ifndef ARCPORT_GAME_SAVESTATE_H
#define ARCPORT_GAME_SAVESTATE_H

#include <stddef.h>
#include <stdint.h>

#include "coop/owned.h"
#include "fmt/save.h"
#include "game/quest.h"
#include "game/worldmap.h"

/* Return status codes (never abort, D-044) */
enum {
    ARC_SAVESTATE_OK        =  0,
    ARC_SAVESTATE_EINVAL    = -1,
    ARC_SAVESTATE_ETRUNC    = -2,
    ARC_SAVESTATE_ERANGE    = -3,
    ARC_SAVESTATE_EMAGIC    = -4,
    ARC_SAVESTATE_ECORRUPT  = -5,
    ARC_SAVESTATE_ENOMEM    = -6,
    ARC_SAVESTATE_EDENIED   = -7,
    ARC_SAVESTATE_ENOENT    = -8,
    ARC_SAVESTATE_EIO       = -9,
};

const char *arc_savestate_strerror(int code);

/* Origin of save/load request (SA-19) */
typedef enum {
    ARC_SAVESTATE_P1        = 0,
    ARC_SAVESTATE_P2        = 1,
    ARC_SAVESTATE_AUTOSAVE  = 2,
} arc_savestate_origin;

/* Writer for .gsi header card (fmt-save.md §4) */
int arc_gsi_write(const arc_gsi *gsi, uint8_t *buf, size_t cap, size_t *out_len);

/* Writer for coop.sav sidecar (fmt-save.md §11) */
int arc_coop_sav_write(const arc_coop_sav *cs, uint8_t *buf, size_t cap, size_t *out_len);

/* Menu peek helper (fmt-save.md §10) */
int arc_savestate_peek_gsi(const uint8_t *buf, size_t len, arc_gsi *out);

/* Telemetry & advisory stats */
typedef struct {
    uint64_t obj_ver_08;
    uint64_t obj_ver_77;
    uint64_t obj_ver_other;
    uint64_t mdy_v2_tail_bytes;
    uint64_t data_sav_rows;
    uint64_t p2_denied;
    uint64_t total_payload_bytes;
    uint32_t file_count;
    uint32_t dir_count;
} arc_savestate_stats;

/* Parsed virtual tree entry */
typedef struct {
    arc_tfai_tag tag;
    char        *name;          /* owned segment name */
    uint32_t     name_len;
    char        *path;          /* owned full virtual path for FILE */
    unsigned     depth;
    uint8_t     *payload;       /* owned raw payload bytes for FILE */
    size_t       payload_len;   /* payload size for FILE */
} arc_savestate_entry;

/* Owned in-memory GSI header */
typedef struct {
    int32_t  version;
    char    *module_name;
    size_t   module_name_len;
    char    *leader_name;
    size_t   leader_name_len;
    int32_t  map_id;
    int32_t  game_time_days;
    int32_t  game_time_ms;
    int32_t  leader_portrait_id;
    int32_t  leader_level;
    int64_t  leader_loc;
    int32_t  story_state;
    char    *display_name;
    size_t   display_name_len;
    int      version_ok;
} arc_savestate_gsi;

/* In-memory slot snapshot */
typedef struct {
    arc_savestate_gsi    gsi;
    arc_coop_sav        coop;
    int                 has_coop_sav;
    int                 active_coop_enabled;

    uint8_t            *guid_dat;
    size_t              guid_dat_len;
    int                 has_guid_dat;

    arc_savestate_entry *entries;
    size_t              entry_count;
    size_t              entry_cap;

    arc_savestate_stats stats;
} arc_savestate;

void arc_savestate_init(arc_savestate *st);
void arc_savestate_free(arc_savestate *st);
int  arc_savestate_set_gsi(arc_savestate *st, const arc_gsi *gsi);
int  arc_savestate_get_gsi(const arc_savestate *st, arc_gsi *out);
const arc_savestate_stats *arc_savestate_get_stats(const arc_savestate *st);
int  arc_savestate_find_payload(const arc_savestate *st,
                                const char *path_or_basename,
                                const uint8_t **out_ptr,
                                size_t *out_len);

/* Load request */
typedef struct {
    arc_savestate_origin    origin;
    const uint8_t          *gsi_buf;
    size_t                  gsi_len;
    const uint8_t          *tfai_buf;
    size_t                  tfai_len;
    const uint8_t          *tfaf_buf;
    size_t                  tfaf_len;
    const uint8_t          *guid_dat_buf;
    size_t                  guid_dat_len;
    int                     force_single_player;
    arc_quest_store        *quest_store;
    const arc_wm_save_dst  *wm_dst;
    arc_coop_owned         *coop_gate;
} arc_savestate_load_req;

int arc_savestate_load(arc_savestate *st, const arc_savestate_load_req *req);

/* Save request & output */
typedef struct {
    arc_savestate_origin    origin;
    const arc_quest_store  *quest_store;
    const arc_coop_sav     *coop_override;
    const arc_wm_save_src  *wm_src;
    arc_coop_owned         *coop_gate;
} arc_savestate_save_req;

typedef struct {
    uint8_t *gsi;
    size_t   gsi_len;
    uint8_t *tfai;
    size_t   tfai_len;
    uint8_t *tfaf;
    size_t   tfaf_len;
    uint8_t *guid_dat;
    size_t   guid_dat_len;
} arc_savestate_save_out;

void arc_savestate_save_out_free(arc_savestate_save_out *out);

int arc_savestate_save(arc_savestate *st,
                       const arc_savestate_save_req *req,
                       arc_savestate_save_out *out);

void arc_savestate_gsi_free(arc_savestate_gsi *gsi);

int arc_savestate_preserve_entries(arc_savestate *dst, const arc_savestate *src);

int arc_savestate_put_file(arc_savestate *st,
                           const char *path_or_name,
                           const uint8_t *payload,
                           size_t payload_len);

int arc_savestate_find_file(const arc_savestate *st,
                            const char *path_or_basename,
                            const uint8_t **out_ptr,
                            size_t *out_len);

int arc_savestate_write_slot_dir(arc_savestate *st,
                                 const arc_savestate_save_req *req,
                                 const char *dir,
                                 const char *slot_name);

int arc_savestate_peek_slot_dir(const char *dir,
                                const char *slot_name,
                                arc_savestate_gsi *out);

int arc_savestate_read_slot_dir(arc_savestate *st,
                                const char *dir,
                                const char *slot_name,
                                const arc_savestate_load_req *opts);

/* ======================================================================== *
 * ARC-12 (Audit #6): original-save restore plan
 * ======================================================================== */

/* Upper bound of dynamic instances restored onto the live scene per load —
 * the engine's parallel per-mob gameplay arrays are fixed-size, so the plan
 * is bounded too; excess records are counted, never applied. */
#define ARC_SAVESTATE_RESTORE_MAX_SPAWNS 256u

/* One restorable dynamic instance from a saved map's mobile.mdy (fmt-save.md
 * §6.3): the record's object type plus its inline Location (property bit 1,
 * INT64 present — the same fact the map loader's inline-location extraction
 * keys on). Art/proto resolution happens in the host through the prototype
 * registry; this descriptor stays pure data. */
typedef struct {
    uint32_t object_type;
    int32_t  tile_x;
    int32_t  tile_y;
    uint8_t  has_location;
} arc_savestate_spawn;

/* Fact-based extraction from a loaded ORIGINAL slot (no SV-MD / SV-DATASAV /
 * SV-ANIM / SV-TIMEEVENT guesswork, fmt-save.md §10/§17): mobile.md diffs are
 * framed + counted but never applied (spike SV-MD), TimeEvent.dat / Anim.dat
 * stay verbatim and are only flagged (SV-ANIM / SV-TIMEEVENT), data.sav rows
 * are advisory only (SV-DATASAV). mobile.mdy dynamic instances of the ACTIVE
 * map become spawn descriptors; other maps' committed state stays untouched
 * for round-trip. Non-clean mobile.md records / bad object headers (the
 * census cases, fmt-save.md §16.1) are counted (md_bad) and skipped — a
 * malformed record never aborts the load. */
typedef struct {
    arc_savestate_spawn spawns[ARC_SAVESTATE_RESTORE_MAX_SPAWNS];
    size_t   spawn_count;     /* descriptors for the ACTIVE map only          */
    size_t   mdy_mob_total;   /* clean mdy mob records across ALL saved maps  */
    size_t   mdy_tail_bytes;  /* opaque V2/unknown tail bytes (SV-MDY)        */
    size_t   timeevent_bytes, anim_bytes;
    int      mdy_tail_unknown, mdy_tail_residue;
    size_t   md_records;      /* framed mobile.md records (clean + bad)       */
    size_t   md_bad;          /* non-clean cases: bad object header/body      */
    int      has_timeevent;   /* raw scheduled-event payload present (§6.4)   */
    int      has_anim;        /* raw animation payload present (§6.4)         */
    size_t   datasav_rows;    /* advisory data.sav INT32[4] row count (§7.1)  */
} arc_savestate_restore_plan;

/* Build the plan from an initialized arc_savestate. `active_map_name` is the
 * loaded map's directory path or basename (both "maps\<map>" and "<map>"
 * work); NULL or "" collects counters only (no spawn descriptors). Returns
 * ARC_SAVESTATE_OK, or ARC_SAVESTATE_EINVAL on null args. */
int arc_savestate_build_restore_plan(const arc_savestate *st,
                                     const char *active_map_name,
                                     arc_savestate_restore_plan *plan);

#define ARC_SAVESTATE_MAX_MD_DIFFS 256u

typedef struct {
    arc_pro_objectid object_id;
    uint32_t         version;
    uint32_t         object_type;
    int              is_prototype;
    int16_t          prop_collection_items;
    size_t           prop_count;
    int32_t          tile_x;
    int32_t          tile_y;
    uint32_t         current_aid; uint8_t has_current_aid;
    uint32_t         object_flags; uint8_t has_object_flags;
    int32_t          hp_pts; uint8_t has_hp_pts;
    int32_t          hp_adj; uint8_t has_hp_adj;
    int32_t          hp_damage; uint8_t has_hp_damage;
    uint32_t         lock_flags; uint8_t has_lock_flags;
    uint8_t          has_location;
} arc_save_md_diff;

/* Read static diffs in save order. NULL or "" selects all maps.
 * out_skipped, if supplied, counts non-clean records and clean records beyond
 * max_diffs. out_diffs may be NULL when max_diffs is zero. Location is optional. */
int arc_savestate_extract_md_diffs(const arc_savestate *st,
                                   const char *active_map_name,
                                   arc_save_md_diff *out_diffs,
                                   size_t max_diffs,
                                   size_t *out_count,
                                   size_t *out_skipped);

/* Map-state payload filter for hosts applying state: non-zero when the
 * virtual payload path "modules/<m>/maps/<map>/..." names the same map as
 * `active_map_dir` ("maps\<map>" or "<map>", case-insensitive basename
 * compare). Exposed so the load host and the plan cannot disagree. */
int arc_savestate_path_is_active_map(const char *payload_path,
                                     const char *active_map_dir);

/* ARC-23/ARC-33: detect the slot's saved ACTIVE map (the map the party was
 * on when the slot was written) — assumption-grade, NEVER proof.
 *
 * The only in-save carrier of the party's location is the V2 character tail
 * (fmt-save.md §6.3) whose 12-byte magic value is UNKNOWN (B-070), so no
 * tail — not even a V2-consistent one — can be positively verified:
 * *confirmed is ALWAYS 0 today and callers MUST gate any coordinate/map
 * adoption on it (never on the returned pick or a numeric window). It can
 * turn 1 only when a future B-070 magic pin positively decodes the tail.
 *
 * Assumption ladder (out_dir is a best guess, not a confirmation): a map
 * whose mobile.mdy leaves a V2-CONSISTENT tail (record-boundary block with
 * no mob header, arc_save_mdy_tail_kind() == ARC_SAVE_MDY_TAIL_UNKNOWN) is a
 * candidate; exactly one candidate -> its normalized "maps\<map>" dir is
 * returned, several -> *ambiguous = 1 and NO map. A RESIDUE tail (mid-record
 * truncation / undecodable body / < 12 B remainder) is proven damage and
 * NEVER makes a map a candidate (ARC-33: a non-empty tail alone is not a
 * party signal). No candidate -> the single committed map dir overall is
 * returned (an early-game slot that only ever visited one map), or nothing
 * when there is none/many. Returns ARC_SAVESTATE_OK, ARC_SAVESTATE_EINVAL
 * on null/zero args, or ARC_SAVESTATE_ERANGE when a committed map name
 * cannot be represented (internal buffer or the caller's cap) — detection
 * then fails closed with an empty out_dir, never a truncated or skewed
 * result. */
int arc_savestate_detect_active_map(const arc_savestate *st,
                                    char *out_dir, size_t cap,
                                    int *ambiguous, int *confirmed);

#endif /* ARCPORT_GAME_SAVESTATE_H */
