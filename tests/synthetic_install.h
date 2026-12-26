/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Shared synthetic install fixture builder for tests (B-103).
 *
 * Constructs a minimal synthetic install under <scratch>/data containing:
 *   - data/maps/map0 (64x64 valid map, 0 fallbacks, 2 lights, 1 portal object)
 *   - data/maps/map1 (64x64 map with unmapped tile IDs to trigger fallbacks)
 *   - data/art/tile (tilename.mes + drt0bse0a.art)
 *   - data/art/facade (facadename.mes + facade0.art)
 *   - data/art/portal (portal.mes + door_oakD1.art fallback)
 */
#ifndef ARCPORT_TESTS_SYNTHETIC_INSTALL_H
#define ARCPORT_TESTS_SYNTHETIC_INSTALL_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "art/artsynth.h"

typedef struct { uint8_t *b; size_t n, cap; } synth_buf;

static inline void synth_bput(synth_buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) {
        x->cap = (x->n + n) * 2 + 256;
        x->b = (uint8_t *)realloc(x->b, x->cap);
    }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}

static inline void synth_bu8(synth_buf *x, uint8_t v) { synth_bput(x, &v, 1); }
static inline void synth_bu32(synth_buf *x, uint32_t v) {
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    synth_bput(x, t, 4);
}
static inline void synth_bu64(synth_buf *x, uint64_t v) {
    for (int i = 0; i < 8; i++) {
        uint8_t c = (uint8_t)(v >> (8 * i));
        synth_bput(x, &c, 1);
    }
}
static inline void synth_bi32(synth_buf *x, int32_t v) { synth_bu32(x, (uint32_t)v); }
static inline void synth_bi16(synth_buf *x, int16_t v) {
    synth_bu8(x, (uint8_t)v);
    synth_bu8(x, (uint8_t)((uint16_t)v >> 8));
}
static inline void synth_bzeros(synth_buf *x, size_t n) {
    while (n--) { synth_bu8(x, 0); }
}

static inline void synth_put_instance_ex(synth_buf *x, uint32_t type, int has_aid, uint32_t aid,
                                         int has_loc, int32_t tx, int32_t ty,
                                         int has_flags, uint32_t flags,
                                         int32_t proto_num)
{
    synth_bu32(x, 0x00000077);                                                /* version */
    synth_bu8(x, 1); synth_bu8(x, 0); synth_bzeros(x, 6); synth_bi32(x, proto_num); synth_bzeros(x, 12);   /* protoId A */
    synth_bu8(x, 2); synth_bu8(x, 0); synth_bzeros(x, 6); synth_bi32(x, 0); synth_bzeros(x, 12);     /* objectId GUID */
    synth_bu32(x, type);                                                      /* objectType */
    synth_bi16(x, 1);                                                         /* propCollectionItems = 1 */

    unsigned blen = (type == 15 || type == 16) ? 20 : ((type >= 5 && type <= 14) ? 16 : 12);
    uint8_t b0 = (has_aid ? 0x01 : 0x00) | (has_loc ? 0x02 : 0x00);
    uint8_t b2 = (has_flags ? 0x04 : 0x00);

    synth_bu8(x, b0);
    synth_bu8(x, 0x00);
    synth_bu8(x, b2);
    synth_bzeros(x, blen - 3);

    if (has_aid) {
        synth_bu32(x, aid);
    }
    if (has_loc) {
        synth_bu8(x, 1);
        synth_bu32(x, (uint32_t)tx);
        synth_bu32(x, (uint32_t)ty);
    }
    if (has_flags) {
        synth_bu32(x, flags);
    }
}

static inline void synth_put_instance(synth_buf *x, uint32_t type, uint32_t aid, uint32_t flags)
{
    synth_put_instance_ex(x, type, 1, aid, 1, 32, 32, 1, flags, 100);
}

static inline void synth_make_file(const char *base, const char *rel, const void *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", base, rel);
    FILE *f = fopen(path, "wb");
    if (f) {
        if (len && data) {
            (void)fwrite(data, 1, len, f);
        }
        fclose(f);
    }
}

static inline void synth_make_dir(const char *base, const char *rel)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", base, rel);
    mkdir(path, 0755);
}

/* Builds synthetic install structure under <scratch>.
 * Creates <scratch>/data with maps and art assets. */
static inline int build_synthetic_install(const char *scratch)
{
    if (!scratch) { return -1; }
    mkdir(scratch, 0755);

    synth_make_dir(scratch, "data");
    synth_make_dir(scratch, "data/maps");
    synth_make_dir(scratch, "data/maps/map0");
    synth_make_dir(scratch, "data/maps/map1");
    synth_make_dir(scratch, "data/maps/map2");
    synth_make_dir(scratch, "data/art");
    synth_make_dir(scratch, "data/art/tile");
    synth_make_dir(scratch, "data/art/facade");
    synth_make_dir(scratch, "data/art/portal");
    synth_make_dir(scratch, "data/dlg");

    /* 1. Name tables */
    const char tilename_mes[] =
        "{0}{drt0}\n"
        "{1}{grass}\n"
        "{2}{dirt}\n";
    synth_make_file(scratch, "data/art/tile/tilename.mes", tilename_mes, strlen(tilename_mes));

    const char facadename_mes[] =
        "{0}{facade0}\n";
    synth_make_file(scratch, "data/art/facade/facadename.mes", facadename_mes, strlen(facadename_mes));

    const char portal_mes[] =
        "{1001}{door_oak01.art}\n";
    synth_make_file(scratch, "data/art/portal/portal.mes", portal_mes, strlen(portal_mes));

    /* 2. Synthetic ART files */
    size_t art_len = 0;
    uint8_t *tile_art = arc_art_synth(1, 80, 40, &art_len);
    if (!tile_art) { return -1; }
    synth_make_file(scratch, "data/art/tile/drt0bse0a.art", tile_art, art_len);
    synth_make_file(scratch, "data/art/facade/facade0.art", tile_art, art_len);
    /* Only write fallback door_oakD1.art (primary door_oak01.art intentionally missing) */
    synth_make_file(scratch, "data/art/portal/door_oakD1.art", tile_art, art_len);
    free(tile_art);

    /* 2b. Synthetic starting dialogue (ARC-17): the --game session opens the
     * crash-site guide dialogue by VFS lookup; all seven-field entries are
     * invented (fmt-dlg.md §2 grammar — no game text). */
    const char virgil_dlg[] =
        "{1}{You have come at last.}{}{0}{}{0}{}\n"
        "{2}{Who are you?}{}{1}{}{3}{}\n"
        "{3}{Your guide. Rest now.}{}{0}{}{0}{}\n";
    synth_make_file(scratch, "data/dlg/01324virgil.dlg",
                    virgil_dlg, strlen(virgil_dlg));

    /* 3. map0: dimensions 64x64, all tiles mapped to valid drt0bse0a.art */
    {
        synth_buf x = {0};
        synth_bu32(&x, 3); synth_bu32(&x, 0); synth_bu64(&x, 64); synth_bu64(&x, 64);
        synth_make_file(scratch, "data/maps/map0/map.prp", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_bu64(&x, 0x3F99999Au); synth_bu64(&x, 1); synth_bu64(&x, 1); synth_bu64(&x, 0); synth_bzeros(&x, 2);
        synth_make_file(scratch, "data/maps/map0/terrain.tdf", x.b, x.n);
        free(x.b);
    }
    {
        /* Valid sector with 2 lights and 4096 tile words of valid drt0 base tile (0x000001C0u) */
        synth_buf x = {0};
        synth_bu32(&x, 2); /* 2 lights */
        /* Light 1 */
        synth_bu64(&x, -1);
        synth_bu64(&x, ((uint64_t)32 << 32) | 32); /* tile (32, 32) */
        synth_bu32(&x, 0); synth_bu32(&x, 0);
        synth_bu32(&x, 0);
        synth_bu32(&x, 0x90000001u);
        synth_bu8(&x, 255); synth_bu8(&x, 200); synth_bu8(&x, 200); synth_bu8(&x, 0);
        synth_bu32(&x, 0xFFFFFFFFu);
        synth_bu32(&x, 0); synth_bu32(&x, 0);
        /* Light 2 */
        synth_bu64(&x, -1);
        synth_bu64(&x, ((uint64_t)33 << 32) | 33); /* tile (33, 33) */
        synth_bu32(&x, 0); synth_bu32(&x, 0);
        synth_bu32(&x, 0);
        synth_bu32(&x, 0x90000002u);
        synth_bu8(&x, 255); synth_bu8(&x, 200); synth_bu8(&x, 200); synth_bu8(&x, 0);
        synth_bu32(&x, 0xFFFFFFFFu);
        synth_bu32(&x, 0); synth_bu32(&x, 0);
        for (int i = 0; i < 4096; i++) {
            synth_bu32(&x, 0x000001C0u);
        }
        synth_bu32(&x, 1); synth_bu32(&x, 0x00AA0000u);
        /* 1 object: damaged oak door (portal fallback chain) */
        synth_put_instance(&x, 3 /* portal */, (3u << 28) | 0x200u /* damaged portal */, 0 /* flags */);
        synth_bu32(&x, 1); /* declared object count at end of .sec */
        synth_make_file(scratch, "data/maps/map0/0.sec", x.b, x.n);
        free(x.b);
    }

    /* 4. map1: dimensions 64x64, tiles contain unmapped IDs to trigger fallbacks */
    {
        synth_buf x = {0};
        synth_bu32(&x, 3); synth_bu32(&x, 0); synth_bu64(&x, 64); synth_bu64(&x, 64);
        synth_make_file(scratch, "data/maps/map1/map.prp", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_bu64(&x, 0x3F99999Au); synth_bu64(&x, 1); synth_bu64(&x, 1); synth_bu64(&x, 0); synth_bzeros(&x, 2);
        synth_make_file(scratch, "data/maps/map1/terrain.tdf", x.b, x.n);
        free(x.b);
    }
    {
        /* Sector with unmapped tile words (num1=50, not in tilename.mes) */
        synth_buf x = {0};
        synth_bu32(&x, 0);
        for (int i = 0; i < 4096; i++) {
            synth_bu32(&x, 0x0C8001C0u); /* num1 = 50 */
        }
        synth_bu32(&x, 1); synth_bu32(&x, 0x00AA0000u); synth_bu32(&x, 0);
        synth_make_file(scratch, "data/maps/map1/0.sec", x.b, x.n);
        free(x.b);
    }

    /* 5. map2: dimensions 64x64, valid tiles with a blocked-mask wall at x=34, y=28..36 */
    {
        synth_buf x = {0};
        synth_bu32(&x, 3); synth_bu32(&x, 0); synth_bu64(&x, 64); synth_bu64(&x, 64);
        synth_make_file(scratch, "data/maps/map2/map.prp", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_bu64(&x, 0x3F99999Au); synth_bu64(&x, 1); synth_bu64(&x, 1); synth_bu64(&x, 0); synth_bzeros(&x, 2);
        synth_make_file(scratch, "data/maps/map2/terrain.tdf", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_bu32(&x, 0); /* 0 lights */
        for (int i = 0; i < 4096; i++) {
            synth_bu32(&x, 0x000001C0u);
        }
        synth_bu32(&x, 1);           /* roof flag 1 = no roofs */
        synth_bu32(&x, 0x00AA0004u); /* ARC_SEC_VER_FULL */
        synth_bu32(&x, 0);           /* tile-script count 0 */
        synth_bzeros(&x, 12);        /* sector script */
        synth_bzeros(&x, 24);        /* block0003 (24 B) */
        /* Blocked mask: wall at x=34, y=28..36 */
        {
            uint8_t mask[512] = {0};
            for (int wy = 28; wy <= 36; wy++) {
                unsigned idx = (unsigned)wy * 64u + 34u;
                mask[idx >> 3] |= (uint8_t)(1u << (idx & 7));
            }
            synth_bput(&x, mask, sizeof mask);
        }
        synth_bu32(&x, 0); /* object count 0 */
        synth_make_file(scratch, "data/maps/map2/0.sec", x.b, x.n);
        free(x.b);
    }

    /* NOTE (ARC-28): the crash-site NPC sandbox lives in its OWN builder
     * below (build_synthetic_crash_site) — adding it to the shared base
     * install changed the default replay map for every other consumer of
     * this header (realmap tests pin objects_drawn/steps against map0). */

    return 0;
}

/* ARC-28 game_gate crash-site sandbox (OPT-IN — call AFTER
 * build_synthetic_install): the --game host loads its dynamic .mob NPCs
 * from this map dir (host-internal name). Same clean-room map shape as
 * map0 (valid tiles, no lights), plus ONE living NPC .mob placed adjacent
 * to the pinned spawn tile (63,63) so the app-level combat scenario can
 * reach it with one interact. A .mob is a single 0x77 arc_obj instance
 * (fmt-mob-sec SA-05 §6): NPC (type 16), unique aid, on-tile location,
 * proto 21 (no .pro in the fixture -> documented placeholder combat
 * stats, ARC-20).                                                          */
static inline int build_synthetic_crash_site(const char *scratch)
{
    if (!scratch) { return -1; }
    {
        synth_make_dir(scratch, "data/maps/arcanum1-024-fixed");
        synth_buf x = {0};
        synth_bu32(&x, 3); synth_bu32(&x, 0); synth_bu64(&x, 64); synth_bu64(&x, 64);
        synth_make_file(scratch, "data/maps/arcanum1-024-fixed/map.prp", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_bu64(&x, 0x3F99999Au); synth_bu64(&x, 1); synth_bu64(&x, 1); synth_bu64(&x, 0); synth_bzeros(&x, 2);
        synth_make_file(scratch, "data/maps/arcanum1-024-fixed/terrain.tdf", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_bu32(&x, 0); /* 0 lights */
        for (int i = 0; i < 4096; i++) {
            synth_bu32(&x, 0x000001C0u);
        }
        synth_bu32(&x, 1);           /* roof flag 1 = no roofs */
        synth_bu32(&x, 0x00AA0004u); /* ARC_SEC_VER_FULL */
        synth_bu32(&x, 0);           /* tile-script count 0 */
        synth_bzeros(&x, 12);        /* sector script */
        synth_bzeros(&x, 24);        /* block0003 (24 B) */
        synth_bzeros(&x, 512);       /* empty blocked mask */
        synth_bu32(&x, 0);           /* object count 0 */
        synth_make_file(scratch, "data/maps/arcanum1-024-fixed/0.sec", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_put_instance_ex(&x, 16 /* NPC */, 1, 0x2101u /* aid */,
                              1, 62, 63, 0, 0, 21 /* proto */);
        synth_make_file(scratch, "data/maps/arcanum1-024-fixed/scout.mob", x.b, x.n);
        free(x.b);
    }

    return 0;
}

/* ARC-38 / S11 sector-script & fail-closed VM sandbox (call AFTER
 * build_synthetic_install on its own scratch dir). Writes a valid 0.sec with
 * sector script 700 (SAP_NEW_SECTOR: HasGold(SFO_PLAYER, 0) -> AdjustGold(+100))
 * and a tile script 701 on (32, 32) that invokes AdjustGold(SFO_ATTACHEE, +500),
 * plus tile scripts 702 on the 8 adjacent neighbor tiles that invoke
 * HealHp(SFO_ATTACHEE, -25) — non-PC operands must fail closed without touching
 * PC gold or HP. */
static inline void synth_write_scr_single(const char *scratch, const char *rel,
                                          int sap, int32_t cond_op,
                                          uint8_t c_t0, uint8_t c_t1, int32_t c_v1,
                                          int32_t then_op,
                                          uint8_t t_t0, uint8_t t_t1, int32_t t_v1)
{
    synth_buf s = {0};
    int32_t num_entries = sap + 1;
    synth_bu32(&s, 0);
    synth_bu32(&s, 0);
    synth_bzeros(&s, 40); /* description */
    synth_bu32(&s, 0);    /* flags */
    synth_bi32(&s, num_entries);
    synth_bi32(&s, num_entries);
    synth_bi32(&s, 0);    /* ptr */
    for (int i = 0; i < num_entries; i++) {
        if (i == sap) {
            synth_bi32(&s, cond_op);
            synth_bu8(&s, c_t0); synth_bu8(&s, c_t1); synth_bzeros(&s, 6);
            synth_bi32(&s, 0); synth_bi32(&s, c_v1); synth_bzeros(&s, 24);
            synth_bi32(&s, then_op);
            synth_bu8(&s, t_t0); synth_bu8(&s, t_t1); synth_bzeros(&s, 6);
            synth_bi32(&s, 0); synth_bi32(&s, t_v1); synth_bzeros(&s, 24);
            synth_bzeros(&s, 44); /* else: SAT_DO_NOTHING */
        } else {
            synth_bzeros(&s, 132);
        }
    }
    synth_make_file(scratch, rel, s.b, s.n);
    free(s.b);
}

static inline int build_synthetic_script_site(const char *scratch)
{
    if (!scratch) { return -1; }
    synth_make_dir(scratch, "data/maps/arcanum1-024-fixed");
    synth_make_dir(scratch, "data/scr");
    {
        synth_buf x = {0};
        synth_bu32(&x, 3); synth_bu32(&x, 0); synth_bu64(&x, 64); synth_bu64(&x, 64);
        synth_make_file(scratch, "data/maps/arcanum1-024-fixed/map.prp", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_bu64(&x, 0x3F99999Au); synth_bu64(&x, 1); synth_bu64(&x, 1); synth_bu64(&x, 0); synth_bzeros(&x, 2);
        synth_make_file(scratch, "data/maps/arcanum1-024-fixed/terrain.tdf", x.b, x.n);
        free(x.b);
    }
    {
        synth_buf x = {0};
        synth_bu32(&x, 0); /* 0 lights */
        for (int i = 0; i < 4096; i++) {
            synth_bu32(&x, 0x000001C0u);
        }
        synth_bu32(&x, 1);           /* roof flag 1 = no roofs */
        synth_bu32(&x, 0x00AA0004u); /* ARC_SEC_VER_FULL */
        /* 9 tile-script nodes: (32,32)->701 plus its 8 neighbors->702 */
        synth_bu32(&x, 9);
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                uint32_t tid = (uint32_t)(32 + dy) * 64u + (uint32_t)(32 + dx);
                int32_t sid = (dx == 0 && dy == 0) ? 701 : 702;
                synth_bu32(&x, 0);   /* node_flags */
                synth_bu32(&x, tid); /* tile_id */
                synth_bu32(&x, 0);   /* script_flags */
                synth_bu32(&x, 0);   /* script_counters */
                synth_bi32(&x, sid); /* script_num */
                synth_bi32(&x, 0);   /* next */
            }
        }
        /* §3.6 sector script: script_id = 700 */
        synth_bu32(&x, 0);
        synth_bi32(&x, 0);
        synth_bi32(&x, 700);
        synth_bzeros(&x, 24);        /* block0003 (24 B) */
        synth_bzeros(&x, 512);       /* empty blocked mask */
        synth_bu32(&x, 0);           /* object count 0 */
        synth_make_file(scratch, "data/maps/arcanum1-024-fixed/0.sec", x.b, x.n);
        free(x.b);
    }
    /* 00700test.scr: SAP_NEW_SECTOR (27): HasGold(SFO_PLAYER, 0) -> AdjustGold(SFO_PLAYER, 100) */
    synth_write_scr_single(scratch, "data/scr/00700test.scr", 27,
                           2 /* SCT_HAS_GOLD */, 21 /* SFO_PLAYER */, 3 /* SVT_NUMBER */, 0,
                           35 /* ARC_CAMP_SAT_ADJUST_GOLD */, 21 /* SFO_PLAYER */, 3 /* SVT_NUMBER */, 100);
    /* 00701fail.scr: SAP_NEW_SECTOR (27): SCT_TRUE -> AdjustGold(SFO_ATTACHEE, 500) */
    synth_write_scr_single(scratch, "data/scr/00701fail.scr", 27,
                           0 /* SCT_TRUE */, 0, 0, 0,
                           35 /* ARC_CAMP_SAT_ADJUST_GOLD */, 1 /* SFO_ATTACHEE */, 3 /* SVT_NUMBER */, 500);
    /* 00702heal.scr: SAP_NEW_SECTOR (27): SCT_TRUE -> HealHp(SFO_ATTACHEE, -25) */
    synth_write_scr_single(scratch, "data/scr/00702heal.scr", 27,
                           0 /* SCT_TRUE */, 0, 0, 0,
                           75 /* ARC_CAMP_SAT_HEAL_HP */, 1 /* SFO_ATTACHEE */, 3 /* SVT_NUMBER */, -25);
    return 0;
}

#endif /* ARCPORT_TESTS_SYNTHETIC_INSTALL_H */
