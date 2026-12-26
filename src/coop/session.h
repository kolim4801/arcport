/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Couch co-op session glue (B-011 / D-046).
 *
 * Ties the platform-independent input pad roster (src/input, D-039) to the
 * deterministic leash sim (src/coop, D-024/D-040), implementing the device ->
 * player policy of docs/plan/coop.md:
 *   - P1 = the first device (the PC / story owner). m+kb is always P1.
 *   - P2 = the second gamepad; it drives one companion slot chosen by P1.
 *   - Hot-plug join: a second gamepad connecting makes P2 join co-op,
 *     controlling the default companion slot at the companion's ACTUAL tile,
 *     which the caller supplies (arc_coop_session_set_companion); the session
 *     never invents a position (no teleport on join or reconnect).
 *   - Hot-plug leave: P2's gamepad disconnecting returns the companion to
 *     AI/follow (co-op leave: slot released, SPECTATE) so a mid-session drop
 *     never soft-locks P1 (D-012/D-024). Removing P1's gamepad does NOT
 *     renumber P2 (stable hotplug, D-039): P2 keeps its companion.
 *
 * Pure and deterministic (no SDL, no heap): the platform layer feeds opaque,
 * stable device instance ids and per-tick integer move intents; this module
 * owns the roster + leash state. Synthetic device/move events drive it in tests
 * with no real hardware (D-025/D-026). */
#ifndef ARCPORT_COOP_SESSION_H
#define ARCPORT_COOP_SESSION_H
#include <stdint.h>
#include "coop/coop.h"
#include "input/detect.h"

typedef struct {
    arc_pad_roster roster;   /* pad instance id -> player (D-039) */
    arc_coop_state coop;     /* leash + camera sim (D-024/D-040) */
    int default_slot;        /* companion slot P2 takes on join (default 0) */
    int companion_x;         /* companion's actual tile (caller-supplied, */
    int companion_y;         /*  updated from the sim when P2 drops)      */
    int companion_known;     /* 0 until set: P2 then spectates on join    */
} arc_coop_session;

/* Initialise a single-player-shaped session: P1 at (p1x,p1y), no pads, P2
 * spectating. cfg NULL => arc_coop_cfg_default. The companion position is
 * unknown until arc_coop_session_set_companion. */
void arc_coop_session_init(arc_coop_session *s, const arc_coop_cfg *cfg,
                           int p1x, int p1y);

/* Report the default companion's actual tile (from the game state). Returns 1
 * if accepted, 0 if (x,y) is outside the map or not walkable (state kept).
 * While P2 controls the companion the sim owns its position; call this for
 * the AI-controlled companion (e.g. before a join, or as it follows). */
int arc_coop_session_set_companion(arc_coop_session *s, int x, int y,
                                   const arc_coop_world *w);

/* A gamepad connected (instance_id is any stable, non-negative int). Returns
 * the player slot it took (ARC_P1 / ARC_P2) or ARC_INPUT_NO_PLAYER when both
 * slots are full / the id is already assigned. When it takes ARC_P2 and the
 * companion position is known, P2 joins co-op controlling default_slot at that
 * tile (in range => CONTROLLED, else REGROUP catch-up); if unknown, P2 holds
 * the slot in the roster but spectates. A reconnect resumes at the tile where
 * the companion was when P2 dropped. */
int arc_coop_session_device_added(arc_coop_session *s, int32_t instance_id,
                                   const arc_coop_world *w);

/* A gamepad disconnected. If it was P2's, the companion returns to AI/follow
 * (arc_coop_leave: slot released, SPECTATE) and its last tile is kept as the
 * companion position. Removing P1's pad only frees P1's
 * slot (stable hotplug). Returns the freed player slot or ARC_INPUT_NO_PLAYER. */
int arc_coop_session_device_removed(arc_coop_session *s, int32_t instance_id,
                                    const arc_coop_world *w);

/* 1 if a second gamepad is driving a companion (slot assigned), else 0. */
int arc_coop_session_p2_active(const arc_coop_session *s);

/* Advance one logic tick with per-player move intents. P2's intent is applied
 * only while P2 is active; otherwise it is ignored (the companion follows AI /
 * the leash catch-up). Thin wrapper over arc_coop_tick. */
void arc_coop_session_tick(arc_coop_session *s, arc_coop_move p1, arc_coop_move p2,
                           const arc_coop_world *w);

#endif /* ARCPORT_COOP_SESSION_H */
