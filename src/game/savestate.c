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
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "game/savestate.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "fmt/fmt.h"

/* ---- error mapping helpers ---------------------------------------------- */

static int map_fmt_error(int fmt_rc)
{
    switch (fmt_rc) {
    case ARC_FMT_OK:     return ARC_SAVESTATE_OK;
    case ARC_FMT_EINVAL: return ARC_SAVESTATE_EINVAL;
    case ARC_FMT_ETRUNC: return ARC_SAVESTATE_ETRUNC;
    case ARC_FMT_ERANGE: return ARC_SAVESTATE_ERANGE;
    case ARC_FMT_EMAGIC: return ARC_SAVESTATE_EMAGIC;
    case ARC_FMT_ENOMEM: return ARC_SAVESTATE_ENOMEM;
    case ARC_FMT_ECODEC: return ARC_SAVESTATE_ECORRUPT;
    default:             return ARC_SAVESTATE_ECORRUPT;
    }
}

static int map_wm_error(arc_wm_status wm_rc)
{
    switch (wm_rc) {
    case ARC_WM_OK:           return ARC_SAVESTATE_OK;
    case ARC_WM_EINVAL:       return ARC_SAVESTATE_EINVAL;
    case ARC_WM_ERANGE:       return ARC_SAVESTATE_ERANGE;
    case ARC_WM_ENOTFOUND:    return ARC_SAVESTATE_ECORRUPT;
    case ARC_WM_EUNSUPPORTED: return ARC_SAVESTATE_ECORRUPT;
    default:                  return ARC_SAVESTATE_ECORRUPT;
    }
}

static int map_quest_error(int q_rc)
{
    switch (q_rc) {
    case ARC_QUEST_OK:      return ARC_SAVESTATE_OK;
    case ARC_QUEST_EINVAL:  return ARC_SAVESTATE_EINVAL;
    case ARC_QUEST_ERANGE:  return ARC_SAVESTATE_ERANGE;
    case ARC_QUEST_EDENIED: return ARC_SAVESTATE_EDENIED;
    default:                return ARC_SAVESTATE_ECORRUPT;
    }
}

const char *arc_savestate_strerror(int code)
{
    switch (code) {
    case ARC_SAVESTATE_OK:       return "OK";
    case ARC_SAVESTATE_EINVAL:   return "invalid argument";
    case ARC_SAVESTATE_ETRUNC:   return "unexpected truncation or length mismatch";
    case ARC_SAVESTATE_ERANGE:   return "value or length out of range";
    case ARC_SAVESTATE_EMAGIC:   return "bad magic header";
    case ARC_SAVESTATE_ECORRUPT: return "corrupted payload or structure";
    case ARC_SAVESTATE_ENOMEM:   return "out of memory";
    case ARC_SAVESTATE_EDENIED:  return "action denied by SA-19 ownership rule";
    case ARC_SAVESTATE_ENOENT:   return "entry or save slot not found";
    case ARC_SAVESTATE_EIO:      return "disk save/load I/O error";
    default:                     return "unknown error";
    }
}

/* ---- little-endian integer writers -------------------------------------- */

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr_i32(uint8_t *p, int32_t v)
{
    wr_u32(p, (uint32_t)v);
}

static void wr_i64(uint8_t *p, int64_t v)
{
    uint64_t u = (uint64_t)v;
    wr_u32(p + 0, (uint32_t)u);
    wr_u32(p + 4, (uint32_t)(u >> 32));
}

static void wr_pstr(uint8_t *buf, size_t *pos, const arc_gsi_str *s)
{
    wr_i32(buf + *pos, (int32_t)s->len);
    *pos += 4;
    if (s->len > 0 && s->ptr) {
        memcpy(buf + *pos, s->ptr, s->len);
        *pos += s->len;
    }
}

static char *dup_str(const char *s, size_t len)
{
    char *p = malloc(len + 1);
    if (!p) {
        return NULL;
    }
    if (len > 0 && s) {
        memcpy(p, s, len);
    }
    p[len] = '\0';
    return p;
}

/* ---- .gsi writer (fmt-save.md §4) --------------------------------------- */

int arc_gsi_write(const arc_gsi *gsi, uint8_t *buf, size_t cap, size_t *out_len)
{
    if (!gsi) {
        return ARC_SAVESTATE_EINVAL;
    }

    if (gsi->module_name.len > (size_t)INT32_MAX ||
        gsi->leader_name.len > (size_t)INT32_MAX ||
        gsi->display_name.len > (size_t)INT32_MAX) {
        return ARC_SAVESTATE_ERANGE;
    }

    if ((gsi->module_name.len > 0 && !gsi->module_name.ptr) ||
        (gsi->leader_name.len > 0 && !gsi->leader_name.ptr) ||
        (gsi->display_name.len > 0 && !gsi->display_name.ptr)) {
        return ARC_SAVESTATE_EINVAL;
    }

    /* Fixed fields: 8 i32s (32 B) + 1 i64 (8 B) + 3 i32 lengths (12 B) = 52 B - 4 = 48 B */
    size_t total = 48;
    if (SIZE_MAX - total < gsi->module_name.len) {
        return ARC_SAVESTATE_ERANGE;
    }
    total += gsi->module_name.len;

    if (SIZE_MAX - total < gsi->leader_name.len) {
        return ARC_SAVESTATE_ERANGE;
    }
    total += gsi->leader_name.len;

    if (SIZE_MAX - total < gsi->display_name.len) {
        return ARC_SAVESTATE_ERANGE;
    }
    total += gsi->display_name.len;

    if (!buf && cap == 0) {
        if (out_len) {
            *out_len = total;
        }
        return ARC_SAVESTATE_OK;
    }

    if (!buf || cap < total) {
        if (out_len) {
            *out_len = total;
        }
        return ARC_SAVESTATE_ERANGE;
    }

    size_t pos = 0;
    /* 1. version */
    wr_i32(buf + pos, gsi->version);
    pos += 4;
    /* 2. module_name */
    wr_pstr(buf, &pos, &gsi->module_name);
    /* 3. leader_name */
    wr_pstr(buf, &pos, &gsi->leader_name);
    /* 4. map_id */
    wr_i32(buf + pos, gsi->map_id);
    pos += 4;
    /* 5. game_time_days */
    wr_i32(buf + pos, gsi->game_time_days);
    pos += 4;
    /* 6. game_time_ms */
    wr_i32(buf + pos, gsi->game_time_ms);
    pos += 4;
    /* 7. leader_portrait_id */
    wr_i32(buf + pos, gsi->leader_portrait_id);
    pos += 4;
    /* 8. leader_level */
    wr_i32(buf + pos, gsi->leader_level);
    pos += 4;
    /* 9. leader_loc */
    wr_i64(buf + pos, gsi->leader_loc);
    pos += 8;
    /* 10. story_state */
    wr_i32(buf + pos, gsi->story_state);
    pos += 4;
    /* 11. display_name */
    wr_pstr(buf, &pos, &gsi->display_name);

    if (out_len) {
        *out_len = pos;
    }
    return ARC_SAVESTATE_OK;
}

/* ---- coop.sav writer (fmt-save.md §11) ----------------------------------- */

int arc_coop_sav_write(const arc_coop_sav *cs, uint8_t *buf, size_t cap, size_t *out_len)
{
    if (!cs) {
        return ARC_SAVESTATE_EINVAL;
    }

    if (!buf && cap == 0) {
        if (out_len) {
            *out_len = ARC_COOP_SAV_SIZE;
        }
        return ARC_SAVESTATE_OK;
    }

    if (!buf || cap < ARC_COOP_SAV_SIZE) {
        if (out_len) {
            *out_len = ARC_COOP_SAV_SIZE;
        }
        return ARC_SAVESTATE_ERANGE;
    }

    uint32_t magic = cs->magic ? cs->magic : ARC_COOP_SAV_MAGIC;
    uint32_t ver = cs->version ? cs->version : ARC_COOP_SAV_VERSION;

    wr_u32(buf + 0, magic);
    wr_u32(buf + 4, ver);
    buf[8]  = cs->coop_enabled;
    buf[9]  = cs->p2_slot_index;
    buf[10] = cs->reserved[0];
    buf[11] = cs->reserved[1];

    if (out_len) {
        *out_len = ARC_COOP_SAV_SIZE;
    }
    return ARC_SAVESTATE_OK;
}

/* ---- menu peek helper (fmt-save.md §10) --------------------------------- */

int arc_savestate_peek_gsi(const uint8_t *buf, size_t len, arc_gsi *out)
{
    if (!buf || !out) {
        return ARC_SAVESTATE_EINVAL;
    }
    int rc = arc_gsi_parse(buf, len, out);
    return map_fmt_error(rc);
}

/* ---- slot lifecycle & accessors ----------------------------------------- */

void arc_savestate_init(arc_savestate *st)
{
    if (st) {
        memset(st, 0, sizeof *st);
    }
}

void arc_savestate_free(arc_savestate *st)
{
    if (!st) {
        return;
    }

    free(st->gsi.module_name);
    free(st->gsi.leader_name);
    free(st->gsi.display_name);
    free(st->guid_dat);

    if (st->entries) {
        for (size_t i = 0; i < st->entry_count; i++) {
            free(st->entries[i].name);
            free(st->entries[i].path);
            free(st->entries[i].payload);
        }
        free(st->entries);
    }

    memset(st, 0, sizeof *st);
}

int arc_savestate_set_gsi(arc_savestate *st, const arc_gsi *gsi)
{
    if (!st || !gsi) {
        return ARC_SAVESTATE_EINVAL;
    }

    if (gsi->module_name.len > (size_t)INT32_MAX ||
        gsi->leader_name.len > (size_t)INT32_MAX ||
        gsi->display_name.len > (size_t)INT32_MAX) {
        return ARC_SAVESTATE_ERANGE;
    }

    if ((gsi->module_name.len > 0 && !gsi->module_name.ptr) ||
        (gsi->leader_name.len > 0 && !gsi->leader_name.ptr) ||
        (gsi->display_name.len > 0 && !gsi->display_name.ptr)) {
        return ARC_SAVESTATE_EINVAL;
    }

    char *mod = dup_str(gsi->module_name.ptr, gsi->module_name.len);
    char *ldr = dup_str(gsi->leader_name.ptr, gsi->leader_name.len);
    char *dsp = dup_str(gsi->display_name.ptr, gsi->display_name.len);

    if (!mod || !ldr || !dsp) {
        free(mod); free(ldr); free(dsp);
        return ARC_SAVESTATE_ENOMEM;
    }

    free(st->gsi.module_name);
    free(st->gsi.leader_name);
    free(st->gsi.display_name);

    st->gsi.module_name = mod;
    st->gsi.module_name_len = gsi->module_name.len;
    st->gsi.leader_name = ldr;
    st->gsi.leader_name_len = gsi->leader_name.len;
    st->gsi.display_name = dsp;
    st->gsi.display_name_len = gsi->display_name.len;

    st->gsi.version = gsi->version;
    st->gsi.version_ok = gsi->version_ok;
    st->gsi.map_id = gsi->map_id;
    st->gsi.game_time_days = gsi->game_time_days;
    st->gsi.game_time_ms = gsi->game_time_ms;
    st->gsi.leader_portrait_id = gsi->leader_portrait_id;
    st->gsi.leader_level = gsi->leader_level;
    st->gsi.leader_loc = gsi->leader_loc;
    st->gsi.story_state = gsi->story_state;

    return ARC_SAVESTATE_OK;
}

int arc_savestate_get_gsi(const arc_savestate *st, arc_gsi *out)
{
    if (!st || !out) {
        return ARC_SAVESTATE_EINVAL;
    }

    memset(out, 0, sizeof *out);
    out->version = st->gsi.version;
    out->version_ok = st->gsi.version_ok;
    out->module_name.ptr = st->gsi.module_name;
    out->module_name.len = st->gsi.module_name_len;
    out->leader_name.ptr = st->gsi.leader_name;
    out->leader_name.len = st->gsi.leader_name_len;
    out->map_id = st->gsi.map_id;
    out->game_time_days = st->gsi.game_time_days;
    out->game_time_ms = st->gsi.game_time_ms;
    out->leader_portrait_id = st->gsi.leader_portrait_id;
    out->leader_level = st->gsi.leader_level;
    out->leader_loc = st->gsi.leader_loc;
    out->story_state = st->gsi.story_state;
    out->display_name.ptr = st->gsi.display_name;
    out->display_name.len = st->gsi.display_name_len;

    return ARC_SAVESTATE_OK;
}

const arc_savestate_stats *arc_savestate_get_stats(const arc_savestate *st)
{
    return st ? &st->stats : NULL;
}

int arc_savestate_find_payload(const arc_savestate *st,
                                const char *path_or_basename,
                                const uint8_t **out_ptr,
                                size_t *out_len)
{
    if (!st || !path_or_basename || !out_ptr || !out_len) {
        return ARC_SAVESTATE_EINVAL;
    }

    for (size_t i = 0; i < st->entry_count; i++) {
        const arc_savestate_entry *e = &st->entries[i];
        if (e->tag != ARC_TFAI_FILE) {
            continue;
        }

        if ((e->path && strcasecmp(e->path, path_or_basename) == 0) ||
            (e->name && strcasecmp(e->name, path_or_basename) == 0)) {
            *out_ptr = e->payload;
            *out_len = e->payload_len;
            return ARC_SAVESTATE_OK;
        }
    }

    return ARC_SAVESTATE_ECORRUPT;
}

/* ---- full slot load ----------------------------------------------------- */

int arc_savestate_load(arc_savestate *st, const arc_savestate_load_req *req)
{
    if (!st || !req) {
        return ARC_SAVESTATE_EINVAL;
    }

    /* SA-19 P2 ownership check: rejected before touching any state */
    if (req->origin == ARC_SAVESTATE_P2) {
        st->stats.p2_denied++;
        if (req->coop_gate) {
            arc_coop_owned_ask(req->coop_gate, ARC_COOP_OWNER_P2,
                               ARC_COOP_CAT_SAVELOAD, ARC_COOP_VERB_CONFIRM,
                               ARC_COOP_OWNER_P1);
        }
        return ARC_SAVESTATE_EDENIED;
    }

    if (!req->gsi_buf || !req->tfai_buf || !req->tfaf_buf) {
        return ARC_SAVESTATE_EINVAL;
    }

    /* Parse into temporary container to guarantee transactional atomicity */
    arc_savestate temp;
    arc_savestate_init(&temp);

    arc_gsi parsed_gsi;
    int rc = arc_gsi_parse(req->gsi_buf, req->gsi_len, &parsed_gsi);
    if (rc != ARC_FMT_OK) {
        return map_fmt_error(rc);
    }

    rc = arc_savestate_set_gsi(&temp, &parsed_gsi);
    if (rc != ARC_SAVESTATE_OK) {
        arc_savestate_free(&temp);
        return rc;
    }

    arc_tfai *ix = NULL;
    rc = arc_tfai_parse(req->tfai_buf, req->tfai_len, &ix);
    if (rc != ARC_FMT_OK) {
        arc_tfai_free(ix);
        arc_savestate_free(&temp);
        return map_fmt_error(rc);
    }

    rc = arc_tfaf_check(ix, req->tfaf_len);
    if (rc != ARC_FMT_OK) {
        arc_tfai_free(ix);
        arc_savestate_free(&temp);
        return map_fmt_error(rc);
    }

    /* Preserve opaque GUID.dat if provided */
    if (req->guid_dat_buf && req->guid_dat_len > 0) {
        temp.guid_dat = malloc(req->guid_dat_len);
        if (!temp.guid_dat) {
            arc_tfai_free(ix);
            arc_savestate_free(&temp);
            return ARC_SAVESTATE_ENOMEM;
        }
        memcpy(temp.guid_dat, req->guid_dat_buf, req->guid_dat_len);
        temp.guid_dat_len = req->guid_dat_len;
        temp.has_guid_dat = 1;
    }

    size_t n_ent = arc_tfai_entry_count(ix);
    temp.entries = calloc(n_ent ? n_ent : 1, sizeof(arc_savestate_entry));
    if (!temp.entries) {
        arc_tfai_free(ix);
        arc_savestate_free(&temp);
        return ARC_SAVESTATE_ENOMEM;
    }
    temp.entry_cap = n_ent;
    temp.entry_count = n_ent; /* All pointers are NULL from calloc; arc_savestate_free safely frees all on any failure */

    /* Copy all entries and payload slices verbatim */
    for (size_t i = 0; i < n_ent; i++) {
        const arc_tfai_entry *e = arc_tfai_entry_at(ix, i);
        arc_savestate_entry *se = &temp.entries[i];

        se->tag = e->tag;
        se->depth = e->depth;
        se->name_len = e->name_len;
        if (e->name) {
            se->name = dup_str(e->name, e->name_len);
            if (!se->name) {
                arc_tfai_free(ix);
                arc_savestate_free(&temp);
                return ARC_SAVESTATE_ENOMEM;
            }
        }
        if (e->path) {
            se->path = dup_str(e->path, strlen(e->path));
            if (!se->path) {
                arc_tfai_free(ix);
                arc_savestate_free(&temp);
                return ARC_SAVESTATE_ENOMEM;
            }
        }

        if (e->tag == ARC_TFAI_DIR) {
            temp.stats.dir_count++;
        } else if (e->tag == ARC_TFAI_FILE) {
            const uint8_t *slice = NULL;
            size_t slen = 0;
            rc = arc_tfaf_extract(e, req->tfaf_buf, req->tfaf_len, &slice, &slen);
            if (rc != ARC_FMT_OK) {
                arc_tfai_free(ix);
                arc_savestate_free(&temp);
                return map_fmt_error(rc);
            }

            se->payload = malloc(slen ? slen : 1);
            if (!se->payload) {
                arc_tfai_free(ix);
                arc_savestate_free(&temp);
                return ARC_SAVESTATE_ENOMEM;
            }
            if (slen > 0) {
                memcpy(se->payload, slice, slen);
            }
            se->payload_len = slen;

            temp.stats.file_count++;
            temp.stats.total_payload_bytes += slen;
        }
    }

    arc_tfai_free(ix);
    ix = NULL;

    /* Subsystem validations, parsing, and telemetry collection */
    for (size_t i = 0; i < temp.entry_count; i++) {
        arc_savestate_entry *se = &temp.entries[i];
        if (se->tag != ARC_TFAI_FILE) {
            continue;
        }

        arc_save_category cat = se->path ? arc_save_classify(se->path) : ARC_SAVE_RAW;

        /* 1. Top-level coop.sav */
        if (se->depth == 0 && se->name && strcasecmp(se->name, "coop.sav") == 0) {
            arc_coop_sav cs;
            int c_rc = arc_coop_sav_parse(se->payload, se->payload_len, &cs);
            if (c_rc == ARC_FMT_OK) {
                temp.has_coop_sav = 1;
                temp.coop = cs;
                if (req->force_single_player) {
                    temp.active_coop_enabled = 0;
                } else {
                    temp.active_coop_enabled = cs.coop_enabled;
                }
            }
        }

        /* 2. Top-level worldmap.sav */
        if (se->depth == 0 && se->name && strcasecmp(se->name, ARC_WM_SAV_PATH) == 0) {
            if (req->wm_dst) {
                arc_wm_status wrc = arc_wm_save_unpack(se->payload, se->payload_len, req->wm_dst);
                if (wrc != ARC_WM_OK) {
                    arc_savestate_free(&temp);
                    return map_wm_error(wrc);
                }
            }
        }

        /* 3. data.sav */
        if (cat == ARC_SAVE_DATASAV) {
            arc_datasav ds;
            rc = arc_datasav_open(se->payload, se->payload_len, &ds);
            if (rc != ARC_FMT_OK) {
                arc_savestate_free(&temp);
                return map_fmt_error(rc);
            }
            temp.stats.data_sav_rows = ds.row_count;
        }

        /* 4. data2.sav */
        if (cat == ARC_SAVE_DATA2SAV) {
            arc_data2 d2;
            rc = arc_data2_open(se->payload, se->payload_len, &d2);
            if (rc != ARC_FMT_OK) {
                arc_savestate_free(&temp);
                return map_fmt_error(rc);
            }

            if (req->quest_store) {
                int qrc = arc_quest_unpack_data2(req->quest_store, se->payload, se->payload_len);
                if (qrc != ARC_QUEST_OK) {
                    arc_savestate_free(&temp);
                    return map_quest_error(qrc);
                }
                arc_quest_import_gsi_story(req->quest_store, temp.gsi.story_state);
            }
        }

        /* 5. Map state payloads: mobile.md and mobile.mdy */
        if (cat == ARC_SAVE_MAPSTATE) {
            if (se->name && strcasecmp(se->name, "mobile.md") == 0) {
                arc_save_md *md = NULL;
                rc = arc_save_md_parse(se->payload, se->payload_len, NULL, NULL, &md);
                if (md) {
                    size_t count = arc_save_md_count(md);
                    for (size_t k = 0; k < count; k++) {
                        arc_save_md_record r;
                        if (arc_save_md_record_at(md, k, &r) == ARC_FMT_OK) {
                            if (r.version == 0x08) {
                                temp.stats.obj_ver_08++;
                            } else if (r.version == 0x77) {
                                temp.stats.obj_ver_77++;
                            } else {
                                temp.stats.obj_ver_other++;
                            }
                        }
                    }
                    arc_save_md_free(md);
                }
            } else if (se->name && strcasecmp(se->name, "mobile.mdy") == 0) {
                arc_save_mdy *mdy = NULL;
                rc = arc_save_mdy_parse(se->payload, se->payload_len, NULL, NULL, &mdy);
                if (mdy) {
                    size_t count = arc_save_mdy_count(mdy);
                    for (size_t k = 0; k < count; k++) {
                        arc_obj o;
                        if (arc_save_mdy_object_at(mdy, k, &o) == ARC_FMT_OK) {
                            if (o.version == 0x08) {
                                temp.stats.obj_ver_08++;
                            } else if (o.version == 0x77) {
                                temp.stats.obj_ver_77++;
                            } else {
                                temp.stats.obj_ver_other++;
                            }
                        }
                    }
                    size_t tail_len = 0;
                    arc_save_mdy_tail(mdy, &tail_len);
                    temp.stats.mdy_v2_tail_bytes += tail_len;
                    arc_save_mdy_free(mdy);
                }
            }
        }
    }

    if (!temp.has_coop_sav) {
        temp.coop.coop_enabled = 0;
        temp.coop.p2_slot_index = 0;
        temp.active_coop_enabled = 0;
    }

    /* Success: commit atomically */
    temp.stats.p2_denied = st->stats.p2_denied;
    arc_savestate_free(st);
    *st = temp;
    return ARC_SAVESTATE_OK;
}

/* ---- full slot save ----------------------------------------------------- */

void arc_savestate_save_out_free(arc_savestate_save_out *out)
{
    if (out) {
        free(out->gsi);
        free(out->tfai);
        free(out->tfaf);
        free(out->guid_dat);
        memset(out, 0, sizeof *out);
    }
}

static int savestate_update_or_insert_file(arc_savestate *st, const char *name,
                                          uint8_t *payload, size_t payload_len)
{
    if (strlen(name) > (size_t)INT32_MAX || payload_len > (size_t)INT32_MAX) {
        free(payload);
        return ARC_SAVESTATE_ERANGE;
    }

    /* 1. Update in-place if top-level file exists */
    for (size_t i = 0; i < st->entry_count; i++) {
        arc_savestate_entry *e = &st->entries[i];
        if (e->depth == 0 && e->tag == ARC_TFAI_FILE && e->name &&
            strcasecmp(e->name, name) == 0) {
            free(e->payload);
            e->payload = payload;
            e->payload_len = payload_len;
            return ARC_SAVESTATE_OK;
        }
    }

    /* Allocate name and path BEFORE mutating st->entries */
    char *dup_name = dup_str(name, strlen(name));
    char *dup_path = dup_str(name, strlen(name));
    if (!dup_name || !dup_path) {
        free(dup_name);
        free(dup_path);
        free(payload);
        return ARC_SAVESTATE_ENOMEM;
    }

    /* 2. Insert before EOF */
    size_t eof_idx = st->entry_count;
    for (size_t i = 0; i < st->entry_count; i++) {
        if (st->entries[i].tag == ARC_TFAI_EOF) {
            eof_idx = i;
            break;
        }
    }

    size_t needed_cap = st->entry_count + ((eof_idx == st->entry_count) ? 2 : 1);
    if (needed_cap > st->entry_cap) {
        size_t new_cap = needed_cap + 16;
        arc_savestate_entry *p = realloc(st->entries, new_cap * sizeof *p);
        if (!p) {
            free(dup_name);
            free(dup_path);
            free(payload);
            return ARC_SAVESTATE_ENOMEM;
        }
        st->entries = p;
        st->entry_cap = new_cap;
    }

    if (eof_idx < st->entry_count) {
        memmove(&st->entries[eof_idx + 1], &st->entries[eof_idx],
                (st->entry_count - eof_idx) * sizeof(arc_savestate_entry));
    }

    arc_savestate_entry *ins = &st->entries[eof_idx];
    memset(ins, 0, sizeof *ins);
    ins->tag = ARC_TFAI_FILE;
    ins->name = dup_name;
    ins->name_len = (uint32_t)strlen(name);
    ins->path = dup_path;
    ins->depth = 0;
    ins->payload = payload;
    ins->payload_len = payload_len;
    st->entry_count++;

    if (eof_idx == st->entry_count - 1) {
        /* Missing EOF tag: append it */
        arc_savestate_entry *eof_ent = &st->entries[st->entry_count];
        memset(eof_ent, 0, sizeof *eof_ent);
        eof_ent->tag = ARC_TFAI_EOF;
        eof_ent->depth = 0;
        st->entry_count++;
    }

    return ARC_SAVESTATE_OK;
}

static int savestate_ensure_eof(arc_savestate *st)
{
    for (size_t i = 0; i < st->entry_count; i++) {
        if (st->entries[i].tag == ARC_TFAI_EOF) {
            return ARC_SAVESTATE_OK;
        }
    }
    if (st->entry_count + 1 > st->entry_cap) {
        size_t new_cap = st->entry_cap ? (st->entry_cap + 8) : 8;
        arc_savestate_entry *p = realloc(st->entries, new_cap * sizeof *p);
        if (!p) {
            return ARC_SAVESTATE_ENOMEM;
        }
        st->entries = p;
        st->entry_cap = new_cap;
    }
    arc_savestate_entry *eof_ent = &st->entries[st->entry_count];
    memset(eof_ent, 0, sizeof *eof_ent);
    eof_ent->tag = ARC_TFAI_EOF;
    eof_ent->depth = 0;
    st->entry_count++;
    return ARC_SAVESTATE_OK;
}

typedef struct { char *buf; size_t len, cap; } preserve_path;

static int preserve_path_append(preserve_path *path, const char *name, size_t name_len)
{
    size_t slash = path->len ? 1u : 0u;
    if (path->len > SIZE_MAX - slash - name_len - 1u) return ARC_SAVESTATE_ENOMEM;
    size_t need = path->len + slash + name_len + 1u;
    if (need > path->cap) {
        size_t cap = path->cap ? path->cap : 64u;
        while (cap < need) {
            if (cap > SIZE_MAX / 2u) { cap = need; break; }
            cap *= 2u;
        }
        char *buf = realloc(path->buf, cap);
        if (!buf) return ARC_SAVESTATE_ENOMEM;
        path->buf = buf;
        path->cap = cap;
    }
    if (slash) path->buf[path->len++] = '/';
    memcpy(path->buf + path->len, name, name_len);
    path->len += name_len;
    path->buf[path->len] = '\0';
    return ARC_SAVESTATE_OK;
}

static uint64_t fnv1a_exact(const char *s, size_t n)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint8_t)s[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static uint64_t fnv1a_ci(const char *s, size_t n)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; ++i) {
        uint8_t c = (uint8_t)s[i];
        if (c >= (uint8_t)'A' && c <= (uint8_t)'Z') c = (uint8_t)(c + ('a' - 'A'));
        h ^= c;
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static int append_entry_copy(arc_savestate *out, const arc_savestate_entry *e,
                             const char *path_override)
{
    if (e->tag == ARC_TFAI_FILE && e->payload_len && !e->payload)
        return ARC_SAVESTATE_ECORRUPT;

    if (out->entry_count == out->entry_cap) {
        if (out->entry_cap > SIZE_MAX / sizeof *out->entries / 2u)
            return ARC_SAVESTATE_ENOMEM;
        size_t cap = out->entry_cap ? out->entry_cap * 2u : 16u;
        arc_savestate_entry *entries = realloc(out->entries, cap * sizeof *entries);
        if (!entries) return ARC_SAVESTATE_ENOMEM;
        out->entries = entries;
        out->entry_cap = cap;
    }

    const char *path = path_override && e->tag == ARC_TFAI_FILE ? path_override : e->path;
    arc_savestate_entry copy = *e;
    copy.name = e->name ? dup_str(e->name, e->name_len) : NULL;
    copy.path = path ? dup_str(path, strlen(path)) : NULL;
    copy.payload = NULL;
    if (e->tag == ARC_TFAI_FILE || e->payload) {
        copy.payload = malloc(e->payload_len ? e->payload_len : 1u);
        if (copy.payload && e->payload_len)
            memcpy(copy.payload, e->payload, e->payload_len);
    }
    if ((e->name && !copy.name) || (path && !copy.path) ||
        ((e->tag == ARC_TFAI_FILE || e->payload) && !copy.payload)) {
        free(copy.name);
        free(copy.path);
        free(copy.payload);
        return ARC_SAVESTATE_ENOMEM;
    }
    out->entries[out->entry_count++] = copy;
    return ARC_SAVESTATE_OK;
}

static int append_src_subtree(arc_savestate *out, const arc_savestate *src,
                              size_t start, size_t end, preserve_path *path,
                              unsigned depth)
{
    if (depth >= 64u) return ARC_SAVESTATE_ECORRUPT;
    const arc_savestate_entry *e = &src->entries[start];
    if (e->tag == ARC_TFAI_FILE) {
        size_t saved = path->len;
        int rc = preserve_path_append(path, e->name, e->name_len);
        if (rc == ARC_SAVESTATE_OK) rc = append_entry_copy(out, e, path->buf);
        path->len = saved;
        if (path->buf) path->buf[saved] = '\0';
        return rc;
    }

    int rc = append_entry_copy(out, e, NULL);
    if (rc != ARC_SAVESTATE_OK) return rc;
    if (start + 1u < end - 1u) {
        size_t saved = path->len;
        rc = preserve_path_append(path, e->name, e->name_len);
        if (rc != ARC_SAVESTATE_OK) return rc;
        for (size_t i = start + 1u; i < end - 1u && rc == ARC_SAVESTATE_OK;) {
            size_t child_end = i + 1u;
            if (src->entries[i].tag == ARC_TFAI_DIR) {
                unsigned src_depth = src->entries[i].depth;
                while (src->entries[child_end].depth > src_depth) ++child_end;
                ++child_end;
            }
            rc = append_src_subtree(out, src, i, child_end, path, depth + 1u);
            i = child_end;
        }
        path->len = saved;
        path->buf[saved] = '\0';
        if (rc != ARC_SAVESTATE_OK) return rc;
    }
    return append_entry_copy(out, &src->entries[end - 1u], NULL);
}

/* Index every subtree once. An open directory temporarily stores its parent. */
static int preserve_index(const arc_savestate *st, size_t **out)
{
    if (!st->entry_count) return ARC_SAVESTATE_OK;
    if (!st->entries) return ARC_SAVESTATE_ECORRUPT;
    if (st->entry_count > SIZE_MAX / sizeof **out) return ARC_SAVESTATE_ENOMEM;
    size_t *ends = malloc(st->entry_count * sizeof *ends);
    if (!ends) return ARC_SAVESTATE_ENOMEM;
    *out = ends;
    size_t parent = SIZE_MAX;
    unsigned depth = 0;
    for (size_t i = 0; i < st->entry_count; ++i) {
        const arc_savestate_entry *e = &st->entries[i];
        switch (e->tag) {
        case ARC_TFAI_FILE:
        case ARC_TFAI_DIR:
            if (e->depth != depth || e->depth >= 64u || !e->name)
                return ARC_SAVESTATE_ECORRUPT;
            ends[i] = i + 1u;
            if (e->tag == ARC_TFAI_DIR) {
                if (depth == UINT_MAX) return ARC_SAVESTATE_ECORRUPT;
                ends[i] = parent;
                parent = i;
                ++depth;
            }
            break;
        case ARC_TFAI_DIREND: {
            if (!depth || e->depth != --depth) return ARC_SAVESTATE_ECORRUPT;
            size_t dir = parent;
            parent = ends[dir];
            ends[dir] = i + 1u;
            break;
        }
        case ARC_TFAI_EOF:
            if (depth || e->depth || i + 1u != st->entry_count)
                return ARC_SAVESTATE_ECORRUPT;
            break;
        default:
            return ARC_SAVESTATE_ECORRUPT;
        }
    }
    return depth ? ARC_SAVESTATE_ECORRUPT : ARC_SAVESTATE_OK;
}

typedef struct {
    size_t start;
    size_t match; /* index in the other level, plus one */
    size_t next;  /* next destination with this exact spelling */
    size_t folded;
    size_t candidate;
    size_t branch[2];
} preserve_child;

typedef struct {
    const arc_savestate_entry *entry;
    size_t head[2];
    size_t rem[2];
    size_t available[2];
} preserve_name;

/* Hash each name to a bucket. Within a bucket, a compressed binary trie
 * bounds collision handling by name length, even for identical hashes.
 * Odd links are leaves. Even links identify internal nodes. Zero is empty.
 */
typedef struct {
    size_t bit;
    size_t branch[2];
} preserve_name_node;

typedef struct {
    size_t *head;
    preserve_name_node *nodes;
    preserve_name *names;
    size_t count;
    size_t cap;
    int folded;
} preserve_names;

static unsigned preserve_name_byte(const arc_savestate_entry *e, size_t pos, int folded)
{
    if (pos >= e->name_len) return 0;
    unsigned c = (uint8_t)e->name[pos];
    if (folded && c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return c + 1u;
}

static unsigned preserve_name_bit(const arc_savestate_entry *e, size_t bit, int folded)
{
    return (preserve_name_byte(e, bit / 9u, folded) >> (bit % 9u)) & 1u;
}

static size_t preserve_name_get(preserve_names *tab, const arc_savestate_entry *e)
{
    uint64_t hash = tab->folded ? fnv1a_ci(e->name, e->name_len)
                                : fnv1a_exact(e->name, e->name_len);
    size_t *head = &tab->head[(size_t)hash & (tab->cap - 1u)];
    size_t link = *head;
    while (link && !(link & 1u)) {
        const preserve_name_node *node = &tab->nodes[link / 2u];
        link = node->branch[preserve_name_bit(e, node->bit, tab->folded)];
    }
    size_t index = link / 2u;
    if (!link) {
        index = ++tab->count;
        *head = index * 2u + 1u;
    } else {
        const arc_savestate_entry *other = tab->names[index].entry;
        size_t pos = 0;
        unsigned diff = 0;
        while (pos < e->name_len || pos < other->name_len) {
            diff = preserve_name_byte(e, pos, tab->folded) ^
                   preserve_name_byte(other, pos, tab->folded);
            if (diff) break;
            ++pos;
        }
        if (!diff) return index;
        size_t bit = pos * 9u;
        while (!(diff & 1u)) {
            ++bit;
            diff >>= 1u;
        }
        size_t *branch = head;
        while (!(*branch & 1u) && tab->nodes[*branch / 2u].bit < bit) {
            preserve_name_node *node = &tab->nodes[*branch / 2u];
            branch = &node->branch[preserve_name_bit(e, node->bit, tab->folded)];
        }
        index = ++tab->count;
        preserve_name_node *node = &tab->nodes[index];
        unsigned side = preserve_name_bit(e, bit, tab->folded);
        node->bit = bit;
        node->branch[side] = index * 2u + 1u;
        node->branch[1u - side] = *branch;
        *branch = index * 2u;
    }
    tab->names[index].entry = e;
    return index;
}

static int preserve_names_init(preserve_names *tab, size_t count, int folded)
{
    if (count >= SIZE_MAX / sizeof *tab->names ||
        count >= SIZE_MAX / sizeof *tab->nodes)
        return ARC_SAVESTATE_ENOMEM;
    tab->cap = 1u;
    while (tab->cap < count) tab->cap *= 2u;
    tab->head = calloc(tab->cap, sizeof *tab->head);
    tab->nodes = malloc((count + 1u) * sizeof *tab->nodes);
    tab->names = calloc(count + 1u, sizeof *tab->names);
    tab->folded = folded;
    return tab->head && tab->nodes && tab->names ? ARC_SAVESTATE_OK : ARC_SAVESTATE_ENOMEM;
}

/* Each radix subtree keeps its smallest eligible destination at its root.
 * Insertion and removal follow at most one path through the bits of a size_t.
 */
static void preserve_offer(preserve_child *children, size_t *root, size_t index)
{
    size_t candidate = index;
    size_t bit = SIZE_MAX ^ (SIZE_MAX >> 1u);
    while (*root) {
        preserve_child *node = &children[*root - 1u];
        if (candidate < node->candidate) {
            size_t previous = node->candidate;
            node->candidate = candidate;
            candidate = previous;
        }
        root = &node->branch[(candidate & bit) != 0];
        bit >>= 1u;
    }
    *root = index;
    children[index - 1u].candidate = candidate;
}

static size_t preserve_take(preserve_child *children, size_t *root)
{
    if (!*root) return 0;
    size_t first = children[*root - 1u].candidate;
    for (;;) {
        preserve_child *node = &children[*root - 1u];
        size_t *next = &node->branch[node->branch[0] == 0];
        if (!*next) {
            *root = 0;
            return first;
        }
        node->candidate = children[*next - 1u].candidate;
        root = next;
    }
}

static void preserve_release(preserve_child *children, preserve_names *folded,
                             preserve_name *name, int dir)
{
    for (size_t k = name->head[dir]; k; k = children[k - 1u].next) {
        preserve_child *child = &children[k - 1u];
        preserve_offer(children, &folded->names[child->folded].available[dir], k);
    }
    name->head[dir] = 0;
}

static int preserve_match(const arc_savestate *dst, preserve_child *dchildren, size_t dn,
                          const arc_savestate *src, preserve_child *schildren, size_t sn)
{
    if (!dn || !sn) return ARC_SAVESTATE_OK;
    if (dn > SIZE_MAX - sn) return ARC_SAVESTATE_ENOMEM;
    preserve_names exact = {0}, folded = {0};
    int rc = preserve_names_init(&exact, dn + sn, 0);
    if (rc == ARC_SAVESTATE_OK) rc = preserve_names_init(&folded, dn + sn, 1);
    if (rc != ARC_SAVESTATE_OK) goto done;

    for (size_t m = 0; m < sn; ++m) {
        preserve_child *child = &schildren[m];
        const arc_savestate_entry *e = &src->entries[child->start];
        child->next = preserve_name_get(&exact, e);
        child->folded = preserve_name_get(&folded, e);
        int dir = e->tag == ARC_TFAI_DIR;
        ++exact.names[child->next].rem[dir];
    }
    for (size_t k = dn; k; --k) {
        preserve_child *child = &dchildren[k - 1u];
        const arc_savestate_entry *e = &dst->entries[child->start];
        preserve_name *name = &exact.names[preserve_name_get(&exact, e)];
        int dir = e->tag == ARC_TFAI_DIR;
        child->folded = preserve_name_get(&folded, e);
        child->next = name->head[dir];
        name->head[dir] = k;
    }
    for (size_t b = 1; b <= exact.count; ++b) {
        for (int dir = 0; dir < 2; ++dir)
            if (!exact.names[b].rem[dir])
                preserve_release(dchildren, &folded, &exact.names[b], dir);
    }

    /* Pass 1: claim all exact-case matches before any folded fallback. */
    for (size_t m = 0; m < sn; ++m) {
        preserve_child *child = &schildren[m];
        const arc_savestate_entry *e = &src->entries[child->start];
        preserve_name *name = &exact.names[child->next];
        int dir = e->tag == ARC_TFAI_DIR;
        --name->rem[dir];
        size_t k = name->head[dir];
        if (k) {
            name->head[dir] = dchildren[k - 1u].next;
            child->match = k;
            dchildren[k - 1u].match = m + 1u;
        }
        /* No future source needs this exact spelling. */
        if (!name->rem[dir]) preserve_release(dchildren, &folded, name, dir);
    }

    /* Pass 2: pair remaining sources with the first unclaimed folded name
     * having the same tag. */
    for (size_t m = 0; m < sn && rc == ARC_SAVESTATE_OK; ++m) {
        preserve_child *child = &schildren[m];
        if (child->match) continue;
        const arc_savestate_entry *e = &src->entries[child->start];
        int dir = e->tag == ARC_TFAI_DIR;
        size_t k = preserve_take(dchildren, &folded.names[child->folded].available[dir]);
        if (k) {
            child->match = k;
            dchildren[k - 1u].match = m + 1u;
        }
    }

done:
    free(exact.head);
    free(exact.nodes);
    free(exact.names);
    free(folded.head);
    free(folded.nodes);
    free(folded.names);
    return rc;
}

static int preserve_children(const arc_savestate *st, const size_t *ends,
                             size_t *pos, preserve_child **children, size_t *count)
{
    size_t start = *pos;
    while (*pos < st->entry_count &&
           (st->entries[*pos].tag == ARC_TFAI_FILE || st->entries[*pos].tag == ARC_TFAI_DIR)) {
        ++*count;
        *pos = ends[*pos];
    }
    if (!*count) return ARC_SAVESTATE_OK;
    if (*count > SIZE_MAX / sizeof **children) return ARC_SAVESTATE_ENOMEM;
    *children = calloc(*count, sizeof **children);
    if (!*children) return ARC_SAVESTATE_ENOMEM;
    for (size_t k = 0; k < *count; ++k) {
        (*children)[k].start = start;
        start = ends[start];
    }
    return ARC_SAVESTATE_OK;
}

static int preserve_indexed_level(arc_savestate *out, const arc_savestate *dst,
                                  const size_t *dst_ends, size_t *di,
                                  const arc_savestate *src, const size_t *src_ends,
                                  size_t *si, int nested, unsigned level_depth,
                                  preserve_path *dst_path)
{
    if (level_depth > 64u) return ARC_SAVESTATE_ECORRUPT;
    preserve_child *dchildren = NULL, *schildren = NULL;
    size_t dn = 0, sn = 0;
    int rc = preserve_children(dst, dst_ends, di, &dchildren, &dn);
    if (rc == ARC_SAVESTATE_OK) rc = preserve_children(src, src_ends, si, &schildren, &sn);
    if (rc == ARC_SAVESTATE_OK) rc = preserve_match(dst, dchildren, dn, src, schildren, sn);

    for (size_t k = 0; k < dn && rc == ARC_SAVESTATE_OK; ++k) {
        const preserve_child *child = &dchildren[k];
        size_t start = child->start;
        const arc_savestate_entry *e = &dst->entries[start];
        if (e->tag == ARC_TFAI_DIR && child->match) {
            rc = append_entry_copy(out, e, NULL);
            if (rc != ARC_SAVESTATE_OK) break;
            size_t saved = dst_path->len;
            rc = preserve_path_append(dst_path, e->name, e->name_len);
            if (rc != ARC_SAVESTATE_OK) break;
            size_t dc = start + 1u, sc = schildren[child->match - 1u].start + 1u;
            rc = preserve_indexed_level(out, dst, dst_ends, &dc, src, src_ends, &sc,
                                        1, level_depth + 1u, dst_path);
            dst_path->len = saved;
            dst_path->buf[saved] = '\0';
            if (rc == ARC_SAVESTATE_OK)
                rc = append_entry_copy(out, &dst->entries[dst_ends[start] - 1u], NULL);
        } else {
            for (size_t j = start; j < dst_ends[start] && rc == ARC_SAVESTATE_OK; ++j)
                rc = append_entry_copy(out, &dst->entries[j], NULL);
        }
    }
    for (size_t m = 0; m < sn && rc == ARC_SAVESTATE_OK; ++m) {
        if (!schildren[m].match) {
            size_t start = schildren[m].start;
            rc = append_src_subtree(out, src, start, src_ends[start], dst_path,
                                    level_depth);
        }
    }
    free(dchildren);
    free(schildren);

    if (rc == ARC_SAVESTATE_OK && !nested) {
        /* Preserve the EOF even when both inputs are unfinished builders. */
        const arc_savestate_entry eof = { .tag = ARC_TFAI_EOF };
        rc = append_entry_copy(out, &eof, NULL);
    }
    if (*di < dst->entry_count) ++*di;
    if (*si < src->entry_count) ++*si;
    return rc;
}

static int preserve_level(arc_savestate *out, const arc_savestate *dst, size_t *di,
                          const arc_savestate *src, size_t *si, int nested,
                          unsigned level_depth, preserve_path *dst_path)
{
    size_t *dst_ends = NULL, *src_ends = NULL;
    int rc = preserve_index(dst, &dst_ends);
    if (rc == ARC_SAVESTATE_OK) rc = preserve_index(src, &src_ends);
    if (rc == ARC_SAVESTATE_OK) {
        rc = preserve_indexed_level(out, dst, dst_ends, di, src, src_ends, si,
                                    nested, level_depth, dst_path);
    }
    free(dst_ends);
    free(src_ends);
    return rc;
}

int arc_savestate_preserve_entries(arc_savestate *dst, const arc_savestate *src)
{
    if (!dst || !src) return ARC_SAVESTATE_EINVAL;
    if (dst == src) return ARC_SAVESTATE_OK;
    arc_savestate tmp;
    arc_savestate_init(&tmp);
    preserve_path path = {0};
    size_t di = 0, si = 0;
    int rc = preserve_level(&tmp, dst, &di, src, &si, 0, 0, &path);
    free(path.buf);
    const arc_savestate *guid = dst->has_guid_dat ? dst : src;
    if (rc == ARC_SAVESTATE_OK && guid->has_guid_dat) {
        tmp.guid_dat = malloc(guid->guid_dat_len ? guid->guid_dat_len : 1);
        if (!tmp.guid_dat) rc = ARC_SAVESTATE_ENOMEM;
        else if (guid->guid_dat_len && !guid->guid_dat) rc = ARC_SAVESTATE_ECORRUPT;
        else {
            if (guid->guid_dat_len) memcpy(tmp.guid_dat, guid->guid_dat, guid->guid_dat_len);
            tmp.guid_dat_len = guid->guid_dat_len; tmp.has_guid_dat = 1;
        }
    }
    if (rc == ARC_SAVESTATE_OK) {
        for (size_t i = 0; i < dst->entry_count; ++i) {
            free(dst->entries[i].name); free(dst->entries[i].path); free(dst->entries[i].payload);
        }
        free(dst->entries); free(dst->guid_dat);
        dst->entries = tmp.entries; dst->entry_count = tmp.entry_count; dst->entry_cap = tmp.entry_cap;
        dst->guid_dat = tmp.guid_dat; dst->guid_dat_len = tmp.guid_dat_len; dst->has_guid_dat = tmp.has_guid_dat;
        tmp.entries = NULL; tmp.entry_count = tmp.entry_cap = 0; tmp.guid_dat = NULL;
    }
    arc_savestate_free(&tmp);
    return rc;
}

int arc_savestate_save(arc_savestate *st,
                       const arc_savestate_save_req *req,
                       arc_savestate_save_out *out)
{
    if (!st || !req || !out) {
        return ARC_SAVESTATE_EINVAL;
    }

    memset(out, 0, sizeof *out);

    /* SA-19 P2 ownership check */
    if (req->origin == ARC_SAVESTATE_P2) {
        st->stats.p2_denied++;
        if (req->coop_gate) {
            arc_coop_owned_ask(req->coop_gate, ARC_COOP_OWNER_P2,
                               ARC_COOP_CAT_SAVELOAD, ARC_COOP_VERB_CONFIRM,
                               ARC_COOP_OWNER_P1);
        }
        return ARC_SAVESTATE_EDENIED;
    }

    /* 1. Sync quest store and pack data2.sav if provided */
    if (req->quest_store) {
        arc_quest_export_gsi_story(req->quest_store, &st->gsi.story_state);

        size_t needed = 0;
        int qrc = arc_quest_pack_data2(req->quest_store, NULL, 0, &needed);
        if (qrc != ARC_QUEST_OK) {
            return map_quest_error(qrc);
        }

        size_t min_bytes = (size_t)ARC_DATA2_MIN_PAIRS * 8u;
        size_t packed_sz = (needed < min_bytes) ? min_bytes : needed;

        uint8_t *packed = calloc(packed_sz ? packed_sz : 1u, 1u);
        if (!packed) {
            return ARC_SAVESTATE_ENOMEM;
        }

        qrc = arc_quest_pack_data2(req->quest_store, packed, packed_sz, &needed);
        if (qrc != ARC_QUEST_OK) {
            free(packed);
            return map_quest_error(qrc);
        }

        int u_rc = savestate_update_or_insert_file(st, "data2.sav", packed, packed_sz);
        if (u_rc != ARC_SAVESTATE_OK) {
            return u_rc;
        }
    }

    /* 2. Co-op override handling */
    if (req->coop_override) {
        st->coop = *req->coop_override;

        int found = 0;
        for (size_t i = 0; i < st->entry_count; i++) {
            arc_savestate_entry *e = &st->entries[i];
            if (e->depth == 0 && e->tag == ARC_TFAI_FILE && e->name &&
                strcasecmp(e->name, "coop.sav") == 0) {
                found = 1;
                uint8_t cbuf[ARC_COOP_SAV_SIZE];
                size_t clen = 0;
                arc_coop_sav_write(&st->coop, cbuf, sizeof cbuf, &clen);
                uint8_t *cpayload = malloc(clen);
                if (!cpayload) {
                    return ARC_SAVESTATE_ENOMEM;
                }
                memcpy(cpayload, cbuf, clen);
                free(e->payload);
                e->payload = cpayload;
                e->payload_len = clen;
                break;
            }
        }

        if (!found && st->coop.coop_enabled != 0) {
            uint8_t cbuf[ARC_COOP_SAV_SIZE];
            size_t clen = 0;
            arc_coop_sav_write(&st->coop, cbuf, sizeof cbuf, &clen);
            uint8_t *cpayload = malloc(clen);
            if (!cpayload) {
                return ARC_SAVESTATE_ENOMEM;
            }
            memcpy(cpayload, cbuf, clen);
            int u_rc = savestate_update_or_insert_file(st, "coop.sav", cpayload, clen);
            if (u_rc != ARC_SAVESTATE_OK) {
                return u_rc;
            }
            st->has_coop_sav = 1;
        }
    }

    /* 3. Worldmap packing */
    if (req->wm_src) {
        size_t needed = 0;
        arc_wm_status wrc = arc_wm_save_pack(req->wm_src, NULL, 0, &needed);
        if (wrc != ARC_WM_OK) {
            return map_wm_error(wrc);
        }

        uint8_t *packed_wm = malloc(needed ? needed : 1);
        if (!packed_wm) {
            return ARC_SAVESTATE_ENOMEM;
        }

        wrc = arc_wm_save_pack(req->wm_src, packed_wm, needed, &needed);
        if (wrc != ARC_WM_OK) {
            free(packed_wm);
            return map_wm_error(wrc);
        }

        int u_rc = savestate_update_or_insert_file(st, ARC_WM_SAV_PATH, packed_wm, needed);
        if (u_rc != ARC_SAVESTATE_OK) {
            return u_rc;
        }
    }

    /* 4. Validate entry sizes and compute total wire sizes */
    int eof_rc = savestate_ensure_eof(st);
    if (eof_rc != ARC_SAVESTATE_OK) {
        return eof_rc;
    }
    size_t tfai_sz = 0;
    size_t tfaf_sz = 0;

    for (size_t i = 0; i < st->entry_count; i++) {
        const arc_savestate_entry *e = &st->entries[i];
        if (e->name_len > (size_t)INT32_MAX) {
            return ARC_SAVESTATE_ERANGE;
        }

        size_t entry_wire = 4; /* tag */
        if (e->tag == ARC_TFAI_FILE) {
            if (e->payload_len > (size_t)INT32_MAX) {
                return ARC_SAVESTATE_ERANGE;
            }
            if (SIZE_MAX - tfaf_sz < e->payload_len) {
                return ARC_SAVESTATE_ERANGE;
            }
            tfaf_sz += e->payload_len;

            entry_wire += 4 + e->name_len + 4;
        } else if (e->tag == ARC_TFAI_DIR) {
            entry_wire += 4 + e->name_len;
        }

        if (SIZE_MAX - tfai_sz < entry_wire) {
            return ARC_SAVESTATE_ERANGE;
        }
        tfai_sz += entry_wire;
    }

    /* 5. Emit out_gsi */
    arc_gsi gsi_view;
    arc_savestate_get_gsi(st, &gsi_view);
    size_t gsi_sz = 0;
    int rc = arc_gsi_write(&gsi_view, NULL, 0, &gsi_sz);
    if (rc != ARC_SAVESTATE_OK) {
        return rc;
    }

    out->gsi = malloc(gsi_sz ? gsi_sz : 1);
    if (!out->gsi) {
        return ARC_SAVESTATE_ENOMEM;
    }

    rc = arc_gsi_write(&gsi_view, out->gsi, gsi_sz, &out->gsi_len);
    if (rc != ARC_SAVESTATE_OK) {
        arc_savestate_save_out_free(out);
        return rc;
    }

    /* 6. Emit out_tfai */
    out->tfai = malloc(tfai_sz ? tfai_sz : 1);
    if (!out->tfai) {
        arc_savestate_save_out_free(out);
        return ARC_SAVESTATE_ENOMEM;
    }

    size_t pos = 0;
    for (size_t i = 0; i < st->entry_count; i++) {
        const arc_savestate_entry *e = &st->entries[i];
        wr_u32(out->tfai + pos, (uint32_t)e->tag);
        pos += 4;
        if (e->tag == ARC_TFAI_FILE || e->tag == ARC_TFAI_DIR) {
            wr_u32(out->tfai + pos, e->name_len);
            pos += 4;
            if (e->name_len > 0 && e->name) {
                memcpy(out->tfai + pos, e->name, e->name_len);
                pos += e->name_len;
            }
            if (e->tag == ARC_TFAI_FILE) {
                wr_u32(out->tfai + pos, (uint32_t)e->payload_len);
                pos += 4;
            }
        }
    }
    out->tfai_len = pos;

    /* 7. Emit out_tfaf in exact depth-first traversal order */
    out->tfaf = malloc(tfaf_sz ? tfaf_sz : 1);
    if (!out->tfaf) {
        arc_savestate_save_out_free(out);
        return ARC_SAVESTATE_ENOMEM;
    }

    pos = 0;
    for (size_t i = 0; i < st->entry_count; i++) {
        if (st->entries[i].tag == ARC_TFAI_FILE) {
            if (st->entries[i].payload_len > 0 && st->entries[i].payload) {
                memcpy(out->tfaf + pos, st->entries[i].payload, st->entries[i].payload_len);
                pos += st->entries[i].payload_len;
            }
        }
    }
    out->tfaf_len = pos;

    /* 8. Emit out_guid_dat if present */
    if (st->has_guid_dat && st->guid_dat_len > 0 && st->guid_dat) {
        out->guid_dat = malloc(st->guid_dat_len);
        if (!out->guid_dat) {
            arc_savestate_save_out_free(out);
            return ARC_SAVESTATE_ENOMEM;
        }
        memcpy(out->guid_dat, st->guid_dat, st->guid_dat_len);
        out->guid_dat_len = st->guid_dat_len;
    } else {
        out->guid_dat = NULL;
        out->guid_dat_len = 0;
    }

    return ARC_SAVESTATE_OK;
}

void arc_savestate_gsi_free(arc_savestate_gsi *gsi)
{
    if (!gsi) {
        return;
    }
    free(gsi->module_name);
    free(gsi->leader_name);
    free(gsi->display_name);
    memset(gsi, 0, sizeof *gsi);
}

int arc_savestate_put_file(arc_savestate *st,
                           const char *path_or_name,
                           const uint8_t *payload,
                           size_t payload_len)
{
    if (!st || !path_or_name || !path_or_name[0] || (!payload && payload_len > 0)) {
        return ARC_SAVESTATE_EINVAL;
    }
    size_t name_len = strlen(path_or_name);
    if (name_len > (size_t)INT32_MAX || payload_len > (size_t)INT32_MAX) {
        return ARC_SAVESTATE_ERANGE;
    }

    uint8_t *dup = malloc(payload_len ? payload_len : 1);
    if (!dup) {
        return ARC_SAVESTATE_ENOMEM;
    }
    if (payload_len > 0) {
        memcpy(dup, payload, payload_len);
    }

    for (size_t i = 0; i < st->entry_count; i++) {
        arc_savestate_entry *e = &st->entries[i];
        if (e->tag != ARC_TFAI_FILE) {
            continue;
        }
        if ((e->path && strcasecmp(e->path, path_or_name) == 0) ||
            (e->depth == 0 && e->name && strcasecmp(e->name, path_or_name) == 0)) {
            free(e->payload);
            e->payload = dup;
            e->payload_len = payload_len;
            return ARC_SAVESTATE_OK;
        }
    }

    if (strchr(path_or_name, '/') != NULL || strchr(path_or_name, '\\') != NULL) {
        free(dup);
        return ARC_SAVESTATE_EINVAL;
    }

    return savestate_update_or_insert_file(st, path_or_name, dup, payload_len);
}

int arc_savestate_find_file(const arc_savestate *st,
                            const char *path_or_basename,
                            const uint8_t **out_ptr,
                            size_t *out_len)
{
    int rc = arc_savestate_find_payload(st, path_or_basename, out_ptr, out_len);
    if (rc == ARC_SAVESTATE_ECORRUPT) {
        return ARC_SAVESTATE_ENOENT;
    }
    return rc;
}

static int slot_name_valid(const char *s)
{
    if (!s || !s[0]) {
        return 0;
    }
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) {
        return 0;
    }
    for (const char *p = s; *p; p++) {
        if (*p == '/' || *p == '\\') {
            return 0;
        }
    }
    return 1;
}

static int build_slot_path(char *dst, size_t cap,
                           const char *dir, const char *slot_name, const char *ext)
{
    int n = snprintf(dst, cap, "%s/%s.%s", dir, slot_name, ext);
    if (n <= 0 || (size_t)n >= cap) {
        return ARC_SAVESTATE_ERANGE;
    }
    return ARC_SAVESTATE_OK;
}

static int mkdir_p(const char *dir)
{
    if (!dir || !dir[0]) {
        return ARC_SAVESTATE_EINVAL;
    }
    size_t len = strlen(dir);
    if (len >= 900) {
        return ARC_SAVESTATE_ERANGE;
    }
    char buf[960];
    memcpy(buf, dir, len + 1);
    while (len > 1 && buf[len - 1] == '/') {
        buf[--len] = '\0';
    }

    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
                return ARC_SAVESTATE_EIO;
            }
            struct stat sb;
            if (stat(buf, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
                return ARC_SAVESTATE_EIO;
            }
            *p = '/';
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
        return ARC_SAVESTATE_EIO;
    }
    struct stat sb;
    if (stat(buf, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
        return ARC_SAVESTATE_EIO;
    }
    return ARC_SAVESTATE_OK;
}

static int write_file_atomic(const char *path, const uint8_t *buf, size_t len)
{
    char tmp[1040];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (n <= 0 || (size_t)n >= sizeof tmp) {
        return ARC_SAVESTATE_ERANGE;
    }

    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        return ARC_SAVESTATE_EIO;
    }
    if (len > 0 && (!buf || fwrite(buf, 1, len, fp) != len)) {
        fclose(fp);
        remove(tmp);
        return ARC_SAVESTATE_EIO;
    }
    if (fflush(fp) != 0 || fclose(fp) != 0) {
        remove(tmp);
        return ARC_SAVESTATE_EIO;
    }
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return ARC_SAVESTATE_EIO;
    }
    return ARC_SAVESTATE_OK;
}

static int read_file_bounded(const char *path, size_t max_bytes,
                             uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return (errno == ENOENT) ? ARC_SAVESTATE_ENOENT : ARC_SAVESTATE_EIO;
    }

    size_t cap = 4096;
    size_t len = 0;
    uint8_t *buf = malloc(cap);
    if (!buf) {
        fclose(fp);
        return ARC_SAVESTATE_ENOMEM;
    }

    for (;;) {
        if (len == cap) {
            if (cap >= max_bytes) {
                free(buf);
                fclose(fp);
                return ARC_SAVESTATE_ERANGE;
            }
            size_t next = (cap <= max_bytes / 2) ? (cap * 2) : max_bytes;
            uint8_t *p = realloc(buf, next);
            if (!p) {
                free(buf);
                fclose(fp);
                return ARC_SAVESTATE_ENOMEM;
            }
            buf = p;
            cap = next;
        }
        size_t want = cap - len;
        size_t got = fread(buf + len, 1, want, fp);
        len += got;
        if (got < want) {
            if (ferror(fp)) {
                free(buf);
                fclose(fp);
                return ARC_SAVESTATE_EIO;
            }
            break;
        }
        if (len >= max_bytes) {
            int extra = fgetc(fp);
            if (extra != EOF) {
                free(buf);
                fclose(fp);
                return ARC_SAVESTATE_ERANGE;
            }
            break;
        }
    }

    fclose(fp);
    *out_buf = buf;
    *out_len = len;
    return ARC_SAVESTATE_OK;
}

int arc_savestate_write_slot_dir(arc_savestate *st,
                                 const arc_savestate_save_req *req,
                                 const char *dir,
                                 const char *slot_name)
{
    if (!st || !req || !dir || !slot_name_valid(slot_name)) {
        return ARC_SAVESTATE_EINVAL;
    }

    char gsi_path[1024], tfai_path[1024], tfaf_path[1024], dat_path[1024];
    int rc = build_slot_path(gsi_path, sizeof gsi_path, dir, slot_name, "gsi");
    if (rc != ARC_SAVESTATE_OK) return rc;
    rc = build_slot_path(tfai_path, sizeof tfai_path, dir, slot_name, "tfai");
    if (rc != ARC_SAVESTATE_OK) return rc;
    rc = build_slot_path(tfaf_path, sizeof tfaf_path, dir, slot_name, "tfaf");
    if (rc != ARC_SAVESTATE_OK) return rc;
    rc = build_slot_path(dat_path, sizeof dat_path, dir, slot_name, "dat");
    if (rc != ARC_SAVESTATE_OK) return rc;

    arc_savestate_save_out out;
    rc = arc_savestate_save(st, req, &out);
    if (rc != ARC_SAVESTATE_OK) {
        return rc;
    }

    rc = mkdir_p(dir);
    if (rc == ARC_SAVESTATE_OK) rc = write_file_atomic(gsi_path, out.gsi, out.gsi_len);
    if (rc == ARC_SAVESTATE_OK) rc = write_file_atomic(tfai_path, out.tfai, out.tfai_len);
    if (rc == ARC_SAVESTATE_OK) rc = write_file_atomic(tfaf_path, out.tfaf, out.tfaf_len);
    if (rc == ARC_SAVESTATE_OK) {
        if (out.guid_dat && out.guid_dat_len > 0) {
            rc = write_file_atomic(dat_path, out.guid_dat, out.guid_dat_len);
        } else {
            (void)remove(dat_path);
        }
    }

    arc_savestate_save_out_free(&out);
    return rc;
}

int arc_savestate_peek_slot_dir(const char *dir,
                                const char *slot_name,
                                arc_savestate_gsi *out)
{
    if (!dir || !slot_name_valid(slot_name) || !out) {
        return ARC_SAVESTATE_EINVAL;
    }
    memset(out, 0, sizeof *out);

    char gsi_path[1024];
    int rc = build_slot_path(gsi_path, sizeof gsi_path, dir, slot_name, "gsi");
    if (rc != ARC_SAVESTATE_OK) {
        return rc;
    }

    uint8_t *buf = NULL;
    size_t len = 0;
    rc = read_file_bounded(gsi_path, 65536u, &buf, &len);
    if (rc != ARC_SAVESTATE_OK) {
        return rc;
    }

    arc_gsi gsi;
    rc = arc_savestate_peek_gsi(buf, len, &gsi);
    if (rc != ARC_SAVESTATE_OK) {
        free(buf);
        return rc;
    }

    out->module_name = dup_str(gsi.module_name.ptr, gsi.module_name.len);
    out->leader_name = dup_str(gsi.leader_name.ptr, gsi.leader_name.len);
    out->display_name = dup_str(gsi.display_name.ptr, gsi.display_name.len);
    if (!out->module_name || !out->leader_name || !out->display_name) {
        free(buf);
        arc_savestate_gsi_free(out);
        return ARC_SAVESTATE_ENOMEM;
    }

    out->version = gsi.version;
    out->module_name_len = gsi.module_name.len;
    out->leader_name_len = gsi.leader_name.len;
    out->map_id = gsi.map_id;
    out->game_time_days = gsi.game_time_days;
    out->game_time_ms = gsi.game_time_ms;
    out->leader_portrait_id = gsi.leader_portrait_id;
    out->leader_level = gsi.leader_level;
    out->leader_loc = gsi.leader_loc;
    out->story_state = gsi.story_state;
    out->display_name_len = gsi.display_name.len;
    out->version_ok = gsi.version_ok;

    free(buf);
    return ARC_SAVESTATE_OK;
}

int arc_savestate_read_slot_dir(arc_savestate *st,
                                const char *dir,
                                const char *slot_name,
                                const arc_savestate_load_req *opts)
{
    if (!st || !dir || !slot_name_valid(slot_name)) {
        return ARC_SAVESTATE_EINVAL;
    }

    char gsi_path[1024], tfai_path[1024], tfaf_path[1024], dat_path[1024];
    int rc = build_slot_path(gsi_path, sizeof gsi_path, dir, slot_name, "gsi");
    if (rc != ARC_SAVESTATE_OK) return rc;
    rc = build_slot_path(tfai_path, sizeof tfai_path, dir, slot_name, "tfai");
    if (rc != ARC_SAVESTATE_OK) return rc;
    rc = build_slot_path(tfaf_path, sizeof tfaf_path, dir, slot_name, "tfaf");
    if (rc != ARC_SAVESTATE_OK) return rc;
    rc = build_slot_path(dat_path, sizeof dat_path, dir, slot_name, "dat");
    if (rc != ARC_SAVESTATE_OK) return rc;

    uint8_t *gsi = NULL, *tfai = NULL, *tfaf = NULL, *dat = NULL;
    size_t gsi_len = 0, tfai_len = 0, tfaf_len = 0, dat_len = 0;

    rc = read_file_bounded(gsi_path, 65536u, &gsi, &gsi_len);
    if (rc != ARC_SAVESTATE_OK) goto cleanup;

    rc = read_file_bounded(tfai_path, 16u * 1024u * 1024u, &tfai, &tfai_len);
    if (rc != ARC_SAVESTATE_OK) goto cleanup;

    rc = read_file_bounded(tfaf_path, 64u * 1024u * 1024u, &tfaf, &tfaf_len);
    if (rc != ARC_SAVESTATE_OK) goto cleanup;

    int dat_rc = read_file_bounded(dat_path, 16u * 1024u * 1024u, &dat, &dat_len);
    if (dat_rc != ARC_SAVESTATE_OK && dat_rc != ARC_SAVESTATE_ENOENT) {
        rc = dat_rc;
        goto cleanup;
    }

    arc_savestate_load_req lreq;
    if (opts) {
        lreq = *opts;
    } else {
        memset(&lreq, 0, sizeof lreq);
        lreq.origin = ARC_SAVESTATE_P1;
    }
    lreq.gsi_buf = gsi;
    lreq.gsi_len = gsi_len;
    lreq.tfai_buf = tfai;
    lreq.tfai_len = tfai_len;
    lreq.tfaf_buf = tfaf;
    lreq.tfaf_len = tfaf_len;
    lreq.guid_dat_buf = dat;
    lreq.guid_dat_len = dat_len;

    rc = arc_savestate_load(st, &lreq);

cleanup:
    free(gsi);
    free(tfai);
    free(tfaf);
    free(dat);
    return rc;
}

/* ---- ARC-12 (Audit #6): original-save restore plan ----------------------- */

static char restore_ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

int arc_savestate_path_is_active_map(const char *payload_path,
                                     const char *active_map_dir)
{
    if (!payload_path || !active_map_dir || !active_map_dir[0]) {
        return 0;
    }
    /* Segment 3 of "modules/<module>/maps/<map>/<file>" is the map name
     * (fmt-save.md §5: seg0=modules, seg2=maps). Both '/' (tree paths) and
     * '\' (engine paths) count as separators. */
    const char *seg = payload_path;
    int idx = 0;
    for (const char *p = payload_path; ; p++) {
        if (*p == '/' || *p == '\\' || *p == '\0') {
            if (idx == 3) {
                break;
            }
            if (*p == '\0') {
                return 0; /* fewer than 4 segments: not a map-state path */
            }
            idx++;
            seg = p + 1;
        }
    }
    size_t seg_len = 0;
    while (seg[seg_len] && seg[seg_len] != '/' && seg[seg_len] != '\\') {
        seg_len++;
    }
    /* Basename of the active map dir ("maps\<map>" or "<map>"). */
    const char *base = active_map_dir;
    for (const char *p = active_map_dir; *p; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    size_t base_len = strlen(base);
    if (seg_len != base_len || seg_len == 0) {
        return 0;
    }
    for (size_t i = 0; i < seg_len; i++) {
        if (restore_ascii_lower(seg[i]) != restore_ascii_lower(base[i])) {
            return 0;
        }
    }
    return 1;
}

/* ARC-23: normalized "maps\<seg>" dir from a map-state payload path — the
 * same segment 3 ("modules/<m>/maps/<map>/...") the matcher above keys on.
 * Returns 1 on success, 0 when the path has no such segment, and -1 when
 * the map name cannot fit the buffer (the caller must fail closed: a map
 * silently dropped from the candidate set would skew the detection). */
static int restore_map_dir_of(const char *vpath, char *out, size_t cap)
{
    const char *seg = vpath;
    int idx = 0;
    for (const char *p = vpath; ; p++) {
        if (*p == '/' || *p == '\\' || *p == '\0') {
            if (idx == 3) {
                break;
            }
            if (*p == '\0') {
                return 0; /* fewer than 4 segments: not a map-state path */
            }
            idx++;
            seg = p + 1;
        }
    }
    size_t seg_len = 0;
    while (seg[seg_len] && seg[seg_len] != '/' && seg[seg_len] != '\\') {
        seg_len++;
    }
    if (seg_len == 0) {
        return 0;
    }
    if (seg_len + 6u > cap) {
        return -1; /* name not representable: caller must fail closed */
    }
    out[0] = 'm'; out[1] = 'a'; out[2] = 'p'; out[3] = 's'; out[4] = '\\';
    for (size_t i = 0; i < seg_len; i++) {
        out[5 + i] = seg[i];
    }
    out[5 + seg_len] = '\0';
    return 1;
}

/* ARC-23 (hook r3): case-insensitive equality of two normalized
 * "maps\<map>" dirs — the engine's paths are Windows-spelled, so the same
 * map can appear with different capitalization across entries. */
static int restore_dir_ci_eq(const char *a, const char *b)
{
    size_t i = 0;
    while (a[i] && b[i]) {
        if (restore_ascii_lower(a[i]) != restore_ascii_lower(b[i])) {
            return 0;
        }
        i++;
    }
    return a[i] == '\0' && b[i] == '\0';
}

int arc_savestate_detect_active_map(const arc_savestate *st,
                                    char *out_dir, size_t cap,
                                    int *ambiguous, int *confirmed)
{
    if (!st || !out_dir || cap == 0) {
        return ARC_SAVESTATE_EINVAL;
    }
    out_dir[0] = '\0';
    if (ambiguous) {
        *ambiguous = 0;
    }
    /* ARC-33: fail-closed by construction — *confirmed stays 0. The only
     * in-save party-location carrier is the V2 character tail whose magic
     * value is UNKNOWN (B-070); without a pinned magic no tail can be
     * positively verified, so the pick below is assumption-grade and callers
     * must not treat it (or any numeric window) as a proven map assignment.
     * A future B-070 pin would verify the tail here before setting this. */
    if (confirmed) {
        *confirmed = 0;
    }

    char cand[2][128];
    size_t cand_n = 0;
    char seen[8][128];
    size_t seen_n = 0;
    int seen_overflow = 0; /* more than 8 distinct map dirs seen */

    for (size_t i = 0; i < st->entry_count; i++) {
        const arc_savestate_entry *se = &st->entries[i];
        if (se->tag != ARC_TFAI_FILE || !se->name || !se->payload ||
            !se->payload_len) {
            continue;
        }
        const char *vpath = se->path ? se->path : se->name;
        if (strcasecmp(se->name, "mobile.mdy") != 0 ||
            arc_save_classify(vpath) != ARC_SAVE_MAPSTATE) {
            continue;
        }
        char dir[128];
        int dir_rc = restore_map_dir_of(vpath, dir, sizeof dir);
        if (dir_rc < 0) {
            /* A committed map whose name cannot be represented must never
             * silently skew the detection (a skipped sole tail map would
             * hand the single-map fallback a WRONG active map): fail the
             * whole call closed — the host then treats the save's active
             * map as undetected and gates the position on provable tiles. */
            out_dir[0] = '\0';
            return ARC_SAVESTATE_ERANGE;
        }
        if (dir_rc == 0) {
            continue;
        }
        int known = 0;
        for (size_t k = 0; k < seen_n; k++) {
            if (restore_dir_ci_eq(seen[k], dir)) {
                known = 1;
                break;
            }
        }
        if (!known) {
            if (seen_n < 8) {
                snprintf(seen[seen_n], sizeof seen[seen_n], "%s", dir);
                seen_n++;
            } else {
                seen_overflow = 1; /* beyond dedup capacity: counted only */
            }
        }
        /* Party runtime state present? (V2/unknown tail, fmt-save.md §6.3).
         * ARC-33: only a V2-CONSISTENT tail (clean record boundary, no mob
         * header, >= 12 B) narrows the assumption — a RESIDUE tail (mid-record
         * truncation / undecodable body / short remainder) is proven parser
         * damage and must NEVER act as a party signal, and even the
         * V2-consistent class is unprovable while the magic value is unknown
         * (B-070): candidacy feeds the assumption pick, never *confirmed. */
        arc_save_mdy *mdy = NULL;
        (void)arc_save_mdy_parse(se->payload, se->payload_len, NULL, NULL, &mdy);
        int party_consistent =
            (mdy && arc_save_mdy_tail_kind(mdy) == ARC_SAVE_MDY_TAIL_UNKNOWN);
        arc_save_mdy_free(mdy);
        if (party_consistent) {
            /* Dedup candidates by name, case-insensitively (the same map
             * dir can be spelled differently across entries) and strictly
             * INDEPENDENT of the seen[] dedup above: a map recorded earlier
             * WITHOUT a tail must still register as a candidate when a
             * later entry carries the party tail. */
            int cand_known = 0;
            for (size_t k = 0; k < cand_n && k < 2u; k++) {
                if (restore_dir_ci_eq(cand[k], dir)) {
                    cand_known = 1;
                    break;
                }
            }
            if (!cand_known) {
                if (cand_n < 2) {
                    snprintf(cand[cand_n], sizeof cand[cand_n], "%s", dir);
                }
                cand_n++;
            }
        }
    }

    const char *picked = NULL;
    if (cand_n == 1) {
        picked = cand[0];
    } else if (cand_n > 1) {
        if (ambiguous) {
            *ambiguous = 1;
        }
    } else if (seen_n == 1 && !seen_overflow) {
        picked = seen[0];
    }
    if (picked) {
        if (strlen(picked) >= cap) {
            /* never report a truncated map name as a successful detect */
            out_dir[0] = '\0';
            return ARC_SAVESTATE_ERANGE;
        }
        snprintf(out_dir, cap, "%s", picked);
    }
    return ARC_SAVESTATE_OK;
}

/* Inline Location (property bit 1, INT64, present) — the same fact the map
 * loader's inline-location extraction keys on (SA-04/SA-05 property codec). */
static void restore_spawn_from_obj(const arc_obj *o, arc_savestate_spawn *sp)
{
    memset(sp, 0, sizeof *sp);
    sp->object_type = o->object_type;
    for (size_t i = 0; i < o->prop_count; i++) {
        const arc_pro_prop *p = &o->props[i];
        if (p->bit == 1u && p->type == ARC_PRO_WT_INT64 && p->present) {
            uint64_t loc = (uint64_t)p->v.i64;
            sp->tile_x = (int32_t)(uint32_t)(loc & 0xFFFFFFFFu);
            sp->tile_y = (int32_t)(uint32_t)(loc >> 32);
            sp->has_location = 1;
            break;
        }
    }
}

static void md_diff_extract_fields(const uint8_t *body, size_t body_len,
                                     arc_save_md_diff *diff)
{
    const size_t version_len = 4;
    if (body_len > 64u * 1024u - version_len) {
        return;
    }
    size_t len = version_len + body_len;
    uint8_t *buf = malloc(len);
    if (!buf) {
        return;
    }
    wr_u32(buf, diff->version);
    memcpy(buf + version_len, body, body_len);

    arc_obj obj;
    (void)arc_obj_parse(buf, len, 0, &diff->version, 1, NULL, NULL, &obj);
    if (obj.outcome == ARC_PRO_OK) {
        for (size_t i = 0; i < obj.prop_count; i++) {
            const arc_pro_prop *p = &obj.props[i];
            if (!p->present) continue;
            if (p->bit == 1u && p->type == ARC_PRO_WT_INT64) {
                uint64_t loc = (uint64_t)p->v.i64;
                diff->tile_x = (int32_t)(uint32_t)loc;
                diff->tile_y = (int32_t)(uint32_t)(loc >> 32);
                diff->has_location = 1;
            } else if (p->type == ARC_PRO_WT_INT32) {
                if (p->bit == 0u) { diff->current_aid = (uint32_t)p->v.i32; diff->has_current_aid = 1; }
                else if (p->bit == 18u) { diff->object_flags = (uint32_t)p->v.i32; diff->has_object_flags = 1; }
                else if (p->bit == 26u) { diff->hp_pts = p->v.i32; diff->has_hp_pts = 1; }
                else if (p->bit == 27u) { diff->hp_adj = p->v.i32; diff->has_hp_adj = 1; }
                else if (p->bit == 28u) { diff->hp_damage = p->v.i32; diff->has_hp_damage = 1; }
                else if (p->bit == 64u && (obj.object_type == 1u || obj.object_type == 2u)) {
                    diff->lock_flags = (uint32_t)p->v.i32; diff->has_lock_flags = 1;
                }
            }
        }
    }
    free(buf);
}

int arc_savestate_extract_md_diffs(const arc_savestate *st,
                                   const char *active_map_name,
                                   arc_save_md_diff *out_diffs,
                                   size_t max_diffs,
                                   size_t *out_count,
                                   size_t *out_skipped)
{
    if (!st || !out_count || (max_diffs > 0 && !out_diffs)) {
        return ARC_SAVESTATE_EINVAL;
    }
    *out_count = 0;
    if (out_skipped) {
        *out_skipped = 0;
    }

    for (size_t i = 0; i < st->entry_count; i++) {
        const arc_savestate_entry *se = &st->entries[i];
        const char *vpath = se->path ? se->path : se->name;
        if (!vpath) {
            continue;
        }
        if (se->tag != ARC_TFAI_FILE || !se->payload || !se->payload_len ||
            arc_save_classify(vpath) != ARC_SAVE_MAPSTATE) {
            continue;
        }
        const char *base = vpath;
        for (const char *p = vpath; *p; p++) {
            if (*p == '/' || *p == '\\') {
                base = p + 1;
            }
        }
        if (strcasecmp(base, "mobile.md") != 0 ||
            (active_map_name && active_map_name[0] &&
             !arc_savestate_path_is_active_map(vpath, active_map_name))) {
            continue;
        }

        /* A malformed stream can still contain framed records. */
        arc_save_md *md = NULL;
        (void)arc_save_md_parse(se->payload, se->payload_len, NULL, NULL, &md);
        if (!md) {
            if (out_skipped) {
                ++*out_skipped;
            }
            continue;
        }
        size_t bytes_len = 0;
        const uint8_t *bytes = arc_save_md_bytes(md, &bytes_len);
        size_t n = arc_save_md_count(md);
        for (size_t k = 0; k < n; k++) {
            arc_save_md_record rec;
            if (arc_save_md_record_at(md, k, &rec) != ARC_FMT_OK ||
                rec.obj_outcome != ARC_PRO_OK || *out_count == max_diffs) {
                if (out_skipped) {
                    ++*out_skipped;
                }
                continue;
            }
            arc_save_md_diff *diff = &out_diffs[(*out_count)++];
            *diff = (arc_save_md_diff){
                .object_id = rec.object_id,
                .version = rec.version,
                .object_type = rec.object_type,
                .is_prototype = rec.is_prototype,
                .prop_collection_items = rec.prop_collection_items,
                .prop_count = rec.prop_count,
            };
            if (bytes && rec.body_off <= bytes_len && rec.body_len <= bytes_len - rec.body_off) {
                md_diff_extract_fields(bytes + rec.body_off, rec.body_len, diff);
            }
        }
        arc_save_md_free(md);
    }
    return ARC_SAVESTATE_OK;
}

int arc_savestate_build_restore_plan(const arc_savestate *st,
                                     const char *active_map_name,
                                     arc_savestate_restore_plan *plan)
{
    if (!st || !plan) {
        return ARC_SAVESTATE_EINVAL;
    }
    memset(plan, 0, sizeof *plan);

    for (size_t i = 0; i < st->entry_count; i++) {
        const arc_savestate_entry *se = &st->entries[i];
        if (se->tag != ARC_TFAI_FILE || !se->name) {
            continue;
        }
        const char *vpath = se->path ? se->path : se->name;

        /* Advisory-only global tables (§7): rows are counted, never
         * interpreted (SV-DATASAV / SV-DATA2 semantics unresolved). */
        if (strcasecmp(se->name, "data.sav") == 0) {
            if (se->payload && se->payload_len) {
                arc_datasav ds;
                if (arc_datasav_open(se->payload, se->payload_len, &ds) == ARC_FMT_OK) {
                    plan->datasav_rows += ds.row_count;
                }
            }
            continue;
        }
        if (arc_save_classify(vpath) != ARC_SAVE_MAPSTATE) {
            continue;
        }
        if (!se->payload || !se->payload_len) {
            continue;
        }

        if (strcasecmp(se->name, "mobile.md") == 0) {
            /* Non-clean records (bad object header/body — the census cases,
             * fmt-save.md §16.1) stop the framing walk but ARE retained with
             * a non-OK outcome: count them and carry on, never fatal. The
             * diffs themselves stay UNAPPLIED (spike SV-MD, §10). */
            arc_save_md *md = NULL;
            (void)arc_save_md_parse(se->payload, se->payload_len, NULL, NULL, &md);
            if (!md) {
                continue;
            }
            size_t n = arc_save_md_count(md);
            for (size_t k = 0; k < n; k++) {
                arc_save_md_record rec;
                if (arc_save_md_record_at(md, k, &rec) != ARC_FMT_OK) {
                    continue;
                }
                plan->md_records++;
                if (rec.obj_outcome != ARC_PRO_OK) {
                    plan->md_bad++;
                }
            }
            arc_save_md_free(md);
        } else if (strcasecmp(se->name, "mobile.mdy") == 0) {
            /* An ECODEC result (V2/unknown tail, §6.3) is expected; records
             * decoded up to the tail are the restorable instances. */
            arc_save_mdy *mdy = NULL;
            (void)arc_save_mdy_parse(se->payload, se->payload_len, NULL, NULL, &mdy);
            if (!mdy) {
                continue;
            }
            size_t n = arc_save_mdy_count(mdy);
            size_t tail_len = 0;
            arc_save_mdy_tail(mdy, &tail_len);
            plan->mdy_mob_total += n;
            plan->mdy_tail_bytes += tail_len;
            if (arc_save_mdy_tail_kind(mdy) == ARC_SAVE_MDY_TAIL_UNKNOWN) plan->mdy_tail_unknown = 1;
            if (arc_save_mdy_tail_kind(mdy) == ARC_SAVE_MDY_TAIL_RESIDUE) plan->mdy_tail_residue = 1;
            if (active_map_name && active_map_name[0] &&
                arc_savestate_path_is_active_map(vpath, active_map_name)) {
                for (size_t k = 0; k < n; k++) {
                    arc_obj o;
                    if (arc_save_mdy_object_at(mdy, k, &o) != ARC_FMT_OK) {
                        continue;
                    }
                    if (plan->spawn_count >= ARC_SAVESTATE_RESTORE_MAX_SPAWNS) {
                        break;
                    }
                    restore_spawn_from_obj(&o, &plan->spawns[plan->spawn_count++]);
                }
            }
            arc_save_mdy_free(mdy);
        } else if (strcasecmp(se->name, "TimeEvent.dat") == 0) {
            /* Raw scheduler queue (§6.4): layout unknown (SV-TIMEEVENT) —
             * preserved verbatim, never replayed; flag presence only. */
            plan->has_timeevent = 1;
            plan->timeevent_bytes += se->payload_len;
        } else if (strcasecmp(se->name, "Anim.dat") == 0) {
            plan->has_anim = 1;
            plan->anim_bytes += se->payload_len;
        }
    }
    return ARC_SAVESTATE_OK;
}
