/* SPDX-License-Identifier: GPL-3.0-or-later */
/* MOB reader. See mob.h and docs/spec/fmt-mob-sec.md (SA-05 §6). */
#include "fmt/mob.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"

struct arc_mob {
    uint8_t *copy;
    size_t   len;
    arc_obj  o;
};

int arc_mob_parse(const uint8_t *buf, size_t len,
                  arc_pro_wire_resolver resolver, void *user, arc_mob **out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }

    arc_mob *m = calloc(1, sizeof *m);
    if (!m) { return ARC_FMT_ENOMEM; }
    m->copy = malloc(len ? len : 1);
    if (!m->copy) { free(m); return ARC_FMT_ENOMEM; }
    if (len) { memcpy(m->copy, buf, len); }
    m->len = len;
    *out = m;

    /* SEC/MOB objects accept both 0x08 and 0x77 version words (B-075); the
     * installed set is overwhelmingly 0x77 (fmt-mob-sec.md §13). */
    static const uint32_t accept[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
    arc_obj_parse(m->copy, len, 0, accept, 2, resolver, user, &m->o);
    /* A plain .mob is one object with nothing after it (SA-05 §6). */
    if (m->o.outcome == ARC_PRO_OK && m->o.end != len) {
        m->o.outcome = ARC_PRO_TRAILING;
    }
    return arc_obj_outcome_code(m->o.outcome);
}

void arc_mob_free(arc_mob *m)
{
    if (!m) { return; }
    free(m->copy);
    free(m);
}

const arc_obj *arc_mob_object(const arc_mob *m) { return m ? &m->o : NULL; }

int arc_mob_ok(const arc_mob *m) { return m && m->o.outcome == ARC_PRO_OK; }

size_t arc_mob_trailing(const arc_mob *m)
{
    if (!m) { return 0; }
    /* Only meaningful once the object itself parsed cleanly. */
    return (m->o.end <= m->len) ? m->len - m->o.end : 0;
}

const uint8_t *arc_mob_bytes(const arc_mob *m, size_t *len_out)
{
    if (len_out) { *len_out = m ? m->len : 0; }
    return m ? m->copy : NULL;
}
