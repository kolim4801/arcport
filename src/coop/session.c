/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "coop/session.h"

void arc_coop_session_init(arc_coop_session *s, const arc_coop_cfg *cfg,
                           int p1x, int p1y)
{
    arc_pad_roster_init(&s->roster);
    arc_coop_init(&s->coop, cfg, p1x, p1y);
    s->default_slot  = 0;        /* first companion (docs/plan/coop.md rule 4) */
    s->companion_x   = 0;
    s->companion_y   = 0;
    s->companion_known = 0;      /* caller supplies the real tile */
}

static int tile_ok(const arc_coop_world *w, int x, int y)
{
    if (!arc_coop_map_valid(w)) return 0;
    if (x < 0 || y < 0 || x >= w->map_w || y >= w->map_h) return 0;
    return !w->walkable || w->walkable(w->ctx, x, y);
}

int arc_coop_session_set_companion(arc_coop_session *s, int x, int y,
                                   const arc_coop_world *w)
{
    if (!tile_ok(w, x, y)) return 0;
    s->companion_x = x;
    s->companion_y = y;
    s->companion_known = 1;
    return 1;
}

int arc_coop_session_device_added(arc_coop_session *s, int32_t instance_id,
                                   const arc_coop_world *w)
{
    int player = arc_pad_roster_add(&s->roster, instance_id);
    if (player == ARC_P2) {
        /* Second gamepad: P2 takes over the companion where it actually is.
         * The leash decides CONTROLLED (in range) vs REGROUP (catch-up). */
        if (s->companion_known && tile_ok(w, s->companion_x, s->companion_y))
            arc_coop_join(&s->coop, s->default_slot, s->companion_x,
                          s->companion_y, w);
    }
    return player;
}

int arc_coop_session_device_removed(arc_coop_session *s, int32_t instance_id,
                                    const arc_coop_world *w)
{
    int player = arc_pad_roster_remove(&s->roster, instance_id);
    if (player == ARC_P2) {
        /* P2 dropped out: hand the companion back to AI/follow so P1 is never
         * leashed to an unpiloted slot (D-012/D-024). */
        if (s->coop.p2 != ARC_COOP_SPECTATE) {
            s->companion_x = s->coop.p2x;   /* companion stays where it was */
            s->companion_y = s->coop.p2y;
            s->companion_known = 1;
        }
        arc_coop_leave(&s->coop);
    }
    (void)w;
    return player;
}

int arc_coop_session_p2_active(const arc_coop_session *s)
{
    return s->coop.p2 != ARC_COOP_SPECTATE;
}

void arc_coop_session_tick(arc_coop_session *s, arc_coop_move p1, arc_coop_move p2,
                           const arc_coop_world *w)
{
    arc_coop_move none = { 0, 0 };
    if (!arc_coop_session_p2_active(s)) p2 = none; /* no companion under P2 */
    arc_coop_tick(&s->coop, p1, p2, w);
    if (s->coop.p2 != ARC_COOP_SPECTATE) {
        s->companion_x = s->coop.p2x;
        s->companion_y = s->coop.p2y;
        s->companion_known = 1;
    }
}
