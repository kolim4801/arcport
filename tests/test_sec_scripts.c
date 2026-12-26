/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-13 tests (audit #12), all on SYNTHETIC data (LEGAL §3 — no game bytes):
 *
 *  1. SEC keeps the script bodies (previously only counts/presence were
 *     exposed): §3.5 tile-script nodes and the §3.6 sector-script record
 *     decode with exact field pins across the gating version words
 *     (NO_INFO .. FULL).
 *  2. Campaign dispatch: binding + firing sector scripts (enter/leave side,
 *     SAP 27) and tile scripts (tile entry) is deterministic — identical
 *     inputs produce identical counter sequences; unbound keys fail closed
 *     with ENOENT (never a guessed script); clear drops exactly one
 *     sector's bindings. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/sec.h"
#include "script/scr.h"
#include "game/campaign.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; \
} } while (0)

/* ---- synthetic SEC builder (fmt-mob-sec.md §3.1-§3.8 layout) ------------- */

static void wr32(uint8_t *b, size_t *n, uint32_t v)
{
    b[*n]     = (uint8_t)(v & 0xFFu);
    b[*n + 1] = (uint8_t)((v >> 8) & 0xFFu);
    b[*n + 2] = (uint8_t)((v >> 16) & 0xFFu);
    b[*n + 3] = (uint8_t)((v >> 24) & 0xFFu);
    *n += 4;
}

static size_t build_sec(uint8_t *buf, size_t cap, uint32_t version,
                        const arc_sec_tile_script *ts, uint32_t ts_n,
                        const arc_sec_object_script *ss)
{
    memset(buf, 0, cap);
    size_t n = 0;
    wr32(buf, &n, 0);                        /* §3.1 light count 0          */
    n += ARC_SEC_TILES * 4;                  /* §3.2 zeroed tile array      */
    wr32(buf, &n, 1);                        /* §3.3 roof flag != 0         */
    wr32(buf, &n, version);                  /* §3.4 version word           */
    if (version >= ARC_SEC_VER_TILE_SCRIPTS) {
        wr32(buf, &n, ts_n);                 /* §3.5 node count             */
        for (uint32_t i = 0; i < ts_n; i++) {
            wr32(buf, &n, ts[i].node_flags);
            wr32(buf, &n, ts[i].tile_id);
            wr32(buf, &n, ts[i].script_flags);
            wr32(buf, &n, ts[i].script_counters);
            wr32(buf, &n, (uint32_t)ts[i].script_num);
            wr32(buf, &n, (uint32_t)ts[i].next);
        }
    }
    if (version >= ARC_SEC_VER_ALL_SCRIPTS) {
        wr32(buf, &n, ss ? ss->counters : 0);   /* §3.6 ObjectScript        */
        wr32(buf, &n, ss ? ss->flags : 0);
        wr32(buf, &n, (uint32_t)(ss ? ss->script_id : 0));
    }
    if (version >= ARC_SEC_VER_BASIC) { n += ARC_SEC_0003_SIZE; }
    if (version >= ARC_SEC_VER_FULL)  { n += ARC_SEC_BLOCKMASK_BYTES; }
    wr32(buf, &n, 0);                        /* §5 object count (EOF-4)     */
    return n;
}

/* ---- synthetic 1-entry .scr (same layout as test_scr_actions) ------------ */

static arc_scr *build_scr(void)
{
    uint8_t buf[512] = {0};
    size_t n = 0;
    uint32_t zero = 0;
    memcpy(buf + n, &zero, 4); n += 4;
    memcpy(buf + n, &zero, 4); n += 4;
    memset(buf + n, 0, 40); n += 40;          /* description                 */
    uint32_t flags = 0;
    memcpy(buf + n, &flags, 4); n += 4;
    int32_t one = 1, zeroi = 0;
    memcpy(buf + n, &one, 4); n += 4;         /* num_entries                 */
    memcpy(buf + n, &one, 4); n += 4;
    memcpy(buf + n, &zeroi, 4); n += 4;
    int32_t ct = SCT_TRUE;
    memcpy(buf + n, &ct, 4); n += 4;
    n += ARC_SCR_NOPERANDS + 4 * ARC_SCR_NOPERANDS;  /* zeroed cond operands */
    int32_t at = SAT_DO_NOTHING;
    memcpy(buf + n, &at, 4); n += 4;
    n += ARC_SCR_NOPERANDS + 4 * ARC_SCR_NOPERANDS;  /* zeroed act operands  */
    int32_t es = SAT_DO_NOTHING;
    memcpy(buf + n, &es, 4); n += 4;
    n += ARC_SCR_NOPERANDS + 4 * ARC_SCR_NOPERANDS;  /* zeroed else operands */
    arc_scr *scr = NULL;
    if (arc_scr_parse(buf, n, &scr) != ARC_SCR_OK) { return NULL; }
    return scr;
}

static void test_sec_bodies(void)
{
    uint8_t buf[25600];
    arc_sec_tile_script ts[2];
    memset(ts, 0, sizeof ts);
    ts[0].node_flags = 1; ts[0].tile_id = 5; ts[0].script_flags = 2;
    ts[0].script_counters = 3; ts[0].script_num = 4242; ts[0].next = 0;
    ts[1].tile_id = 4000; ts[1].script_num = 0;          /* empty node      */
    arc_sec_object_script ss = { 7, 9, 512 };

    arc_sec *s = NULL;
    size_t n = build_sec(buf, sizeof buf, ARC_SEC_VER_FULL, ts, 2, &ss);
    EXPECT(arc_sec_parse(buf, n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(arc_sec_version(s) == (int32_t)ARC_SEC_VER_FULL);
    EXPECT(arc_sec_tile_script_count(s) == 2);
    EXPECT(arc_sec_accounting_ok(s));
    arc_sec_tile_script t; memset(&t, 0, sizeof t);
    EXPECT(arc_sec_tile_script_at(s, 0, &t) == ARC_FMT_OK);
    EXPECT(t.node_flags == 1 && t.tile_id == 5 && t.script_flags == 2);
    EXPECT(t.script_counters == 3 && t.script_num == 4242 && t.next == 0);
    EXPECT(arc_sec_tile_script_at(s, 1, &t) == ARC_FMT_OK);
    EXPECT(t.tile_id == 4000 && t.script_num == 0);
    EXPECT(arc_sec_tile_script_at(s, 2, &t) == ARC_FMT_EINVAL);
    EXPECT(arc_sec_tile_script_at(s, 0, NULL) == ARC_FMT_EINVAL);
    arc_sec_object_script o; memset(&o, 0, sizeof o);
    EXPECT(arc_sec_sector_script(s, &o) == ARC_FMT_OK);
    EXPECT(o.counters == 7 && o.flags == 9 && o.script_id == 512);
    arc_sec_free(s); s = NULL;

    /* TILE_SCRIPTS-only sector: tile list present, no §3.6 block */
    n = build_sec(buf, sizeof buf, ARC_SEC_VER_TILE_SCRIPTS, ts, 1, NULL);
    EXPECT(arc_sec_parse(buf, n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(arc_sec_tile_script_count(s) == 1);
    EXPECT(arc_sec_tile_script_at(s, 0, &t) == ARC_FMT_OK && t.script_num == 4242);
    EXPECT(arc_sec_sector_script(s, &o) == ARC_FMT_ENOENT);
    arc_sec_free(s); s = NULL;

    /* NO_INFO sector: neither script block exists */
    n = build_sec(buf, sizeof buf, ARC_SEC_VER_NO_INFO, NULL, 0, NULL);
    EXPECT(arc_sec_parse(buf, n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(arc_sec_tile_script_count(s) == 0);
    EXPECT(arc_sec_tile_script_at(s, 0, &t) == ARC_FMT_ENOENT);
    EXPECT(arc_sec_sector_script(s, &o) == ARC_FMT_ENOENT);
    arc_sec_free(s); s = NULL;

    /* all-zero §3.6 record is RETURNED as-is (caller applies 0 = none) */
    arc_sec_object_script z = { 0, 0, 0 };
    n = build_sec(buf, sizeof buf, ARC_SEC_VER_ALL_SCRIPTS, NULL, 0, &z);
    EXPECT(arc_sec_parse(buf, n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(arc_sec_sector_script(s, &o) == ARC_FMT_OK && o.script_id == 0);
    EXPECT(arc_sec_has_block0003(s) == 0);
    arc_sec_free(s);
}

static void test_campaign_dispatch(void)
{
    arc_scr *scr = build_scr();
    EXPECT(scr != NULL);
    arc_scr *scr2 = build_scr();
    EXPECT(scr2 != NULL);

    arc_campaign c1;
    EXPECT(arc_campaign_init(&c1, NULL) == ARC_CAMPAIGN_OK);

    /* sector actor ids: encodable range round-trips, outside fails closed.
     * 11-bit biased coords keep clear of the 0x5EC00000 base bits -- an OR
     * over a set base bit would alias (the reason this is NOT 12-bit). */
    EXPECT(arc_campaign_sector_actor_id(0, 0) ==
           (ARC_CAMPAIGN_SECTOR_ACTOR_BASE | (1024u << 11) | 1024u));
    EXPECT(arc_campaign_sector_actor_id(1, 0) ==
           (ARC_CAMPAIGN_SECTOR_ACTOR_BASE | (1025u << 11) | 1024u));
    EXPECT(arc_campaign_sector_actor_id(-1024, 1023) != 0);
    EXPECT(arc_campaign_sector_actor_id(1024, 0) == 0);
    EXPECT(arc_campaign_sector_actor_id(0, -1025) == 0);

    uint32_t skey = arc_campaign_sector_actor_id(3, 4);
    EXPECT(skey != 0);

    /* unbound: ENOENT, no counters, never a guessed script */
    EXPECT(arc_campaign_fire_sector(&c1, skey, 1, NULL) == ARC_CAMPAIGN_ENOENT);
    EXPECT(c1.sector_sap_fires == 0);
    EXPECT(arc_campaign_fire_tile(&c1, skey, 5, NULL, NULL) ==
           ARC_CAMPAIGN_EINVAL);
    EXPECT(c1.tile_sap_fires == 0);

    /* enter + leave dispatch (both fire SAP 27 — open question O-ARC13-L) */
    EXPECT(arc_campaign_bind_sector_script(&c1, skey, scr) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_fire_sector(&c1, skey, 1, NULL) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_fire_sector(&c1, skey, 0, NULL) == ARC_CAMPAIGN_OK);
    EXPECT(c1.sector_sap_fires == 2);
    /* rebind replaces the binding (no duplicate, no double fire) */
    EXPECT(arc_campaign_bind_sector_script(&c1, skey, scr2) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_fire_sector(&c1, skey, 1, NULL) == ARC_CAMPAIGN_OK);
    EXPECT(c1.sector_sap_fires == 3);

    /* tile scripts: direct fire — the host passes the resolved script; the
     * dispatch table is NOT involved (every scripted tile dispatchable) */
    EXPECT(arc_campaign_bind_tile_script(&c1, skey, 5, scr) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_bind_tile_script(&c1, skey, 6, scr2) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_bind_tile_script(&c1, skey, 4096, scr) ==
           ARC_CAMPAIGN_EINVAL);
    EXPECT(arc_campaign_fire_tile(&c1, skey, 5, scr, NULL) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_fire_tile(&c1, skey, 5, scr, NULL) == ARC_CAMPAIGN_OK);
    EXPECT(c1.tile_sap_fires == 2);
    EXPECT(arc_campaign_fire_tile(&c1, skey, 7, NULL, NULL) ==
           ARC_CAMPAIGN_EINVAL);   /* no script resolved: never fires */
    EXPECT(arc_campaign_fire_tile(&c1, skey, 4096, scr, NULL) ==
           ARC_CAMPAIGN_EINVAL);
    EXPECT(c1.tile_sap_fires == 2);

    /* a different sector's key never sees this sector's BINDINGS */
    uint32_t other = arc_campaign_sector_actor_id(3, 5);
    EXPECT(arc_campaign_fire_sector(&c1, other, 1, NULL) == ARC_CAMPAIGN_ENOENT);

    /* clear drops exactly this sector's bindings */
    EXPECT(arc_campaign_clear_sector_scripts(&c1, skey) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_fire_sector(&c1, skey, 1, NULL) == ARC_CAMPAIGN_ENOENT);
    EXPECT(c1.sector_sap_fires == 3 && c1.tile_sap_fires == 2);
    EXPECT(arc_campaign_clear_sector_scripts(&c1, skey) == ARC_CAMPAIGN_ENOENT);

    /* determinism: an identical fresh campaign reproduces the sequence */
    EXPECT(arc_campaign_bind_sector_script(&c1, other, scr) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_bind_tile_script(&c1, other, 9, scr) == ARC_CAMPAIGN_OK);
    arc_campaign c2;
    EXPECT(arc_campaign_init(&c2, NULL) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_bind_sector_script(&c2, other, scr) == ARC_CAMPAIGN_OK);
    EXPECT(arc_campaign_bind_tile_script(&c2, other, 9, scr) == ARC_CAMPAIGN_OK);
    for (int k = 0; k < 3; k++) {
        EXPECT(arc_campaign_fire_sector(&c1, other, 1, NULL) == ARC_CAMPAIGN_OK);
        EXPECT(arc_campaign_fire_sector(&c2, other, 1, NULL) == ARC_CAMPAIGN_OK);
        EXPECT(arc_campaign_fire_tile(&c1, other, 9, scr, NULL) ==
               ARC_CAMPAIGN_OK);
        EXPECT(arc_campaign_fire_tile(&c2, other, 9, scr, NULL) ==
               ARC_CAMPAIGN_OK);
    }
    EXPECT(c1.sector_sap_fires == 6 && c1.tile_sap_fires == 5);
    EXPECT(c2.sector_sap_fires == 3 && c2.tile_sap_fires == 3);
    arc_campaign_clear_all_sector_scripts(&c1);
    arc_campaign_clear_all_sector_scripts(&c2);
    EXPECT(arc_campaign_fire_sector(&c1, other, 1, NULL) == ARC_CAMPAIGN_ENOENT);
    EXPECT(arc_campaign_fire_sector(&c2, other, 1, NULL) == ARC_CAMPAIGN_ENOENT);

    arc_scr_free(scr);
    arc_scr_free(scr2);
}

int main(void)
{
    test_sec_bodies();
    test_campaign_dispatch();
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); }
    return fails ? 1 : 0;
}
