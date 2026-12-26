/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Live couch co-op input translation (B-056 part a).
 *
 * The SDL-free half of wiring real pads into the co-op session: it turns the
 * abstract device-event stream (src/input/event.h — ARC_EV_PAD_AXIS left stick +
 * ARC_EV_PAD_BUTTON dpad, already resolved to a player slot by the platform
 * adapter src/platform/input_sdl.c) into per-logic-tick arc_coop_move intents,
 * and routes pad connect/disconnect into the stable-hotplug roster + leash sim
 * (arc_coop_session, D-039/D-046). No SDL, no heap: it keeps only per-player
 * stick/dpad state, so synthetic events exercise add/remove ordering, the P2
 * drop -> AI/follow hand-off, the P1-pad-drop-keeps-P2 invariant and the stick
 * deadzone/dpad -> move mapping in unit tests with no real hardware
 * (D-025/D-026). The SDL_Event -> abstract-event step lives in the platform
 * adapter; this layer never sees SDL.
 */
#ifndef ARCPORT_COOP_LIVE_INPUT_H
#define ARCPORT_COOP_LIVE_INPUT_H
#include <stdint.h>
#include "coop/session.h"
#include "input/event.h"

/* Default left-stick deadzone in raw axis units (-32768..32767). Matches the
 * gamepad translator default (src/input/bindings.c tune.deadzone): stick
 * magnitude at or below this reads as neutral. */
#define ARC_COOP_STICK_DEADZONE 8000

/* Bounded catch-up cap for live play: the most logic ticks a single present
 * frame may advance (B-056). At the 100 Hz placeholder tick (10 ms) this is
 * 80 ms of sim per frame — several 60 Hz frames of slack — after which a stalled
 * present drops its backlog instead of slowing the sim. Provisional harness
 * value (the real tick length is B-003); isolated behind this name so it tunes
 * without touching the driver. */
#define ARC_COOP_LIVE_MAX_CATCHUP_TICKS 8u

/* dpad bits within arc_coop_live.dpad. */
enum {
    ARC_COOP_DPAD_UP = 0,
    ARC_COOP_DPAD_DOWN,
    ARC_COOP_DPAD_LEFT,
    ARC_COOP_DPAD_RIGHT
};

/* Per-player live move state. One instance drives both slots (the event's
 * device field selects the player). Pure data; no SDL/handle state. */
typedef struct {
    int16_t lx[ARC_PLAYER_COUNT];  /* latest left-stick X (raw axis units) */
    int16_t ly[ARC_PLAYER_COUNT];  /* latest left-stick Y (raw; + = down/south) */
    uint8_t dpad[ARC_PLAYER_COUNT]; /* bitmask of held dpad directions */
    int32_t deadzone;              /* stick deadzone (axis units) */
} arc_coop_live;

/* Initialise with a stick deadzone; <= 0 falls back to ARC_COOP_STICK_DEADZONE. */
void arc_coop_live_init(arc_coop_live *L, int32_t deadzone);

/* A pad connected (stable instance id). Routes to the session roster + leash
 * (P1 = first device, P2 = second gamepad; stable hotplug D-039) and resets the
 * taken slot's move state so a fresh pad starts neutral. Returns the player slot
 * it took (ARC_P1/ARC_P2) or ARC_INPUT_NO_PLAYER. */
int arc_coop_live_pad_added(arc_coop_live *L, arc_coop_session *s,
                            int32_t instance_id, const arc_coop_world *w);

/* A pad disconnected. Routes to the session (P2 drop -> companion to AI/follow;
 * P1 drop frees only P1, keeping P2 — D-039) and clears the freed slot's move
 * state so an unplugged pad never leaves the PC/companion drifting. Returns the
 * freed player slot or ARC_INPUT_NO_PLAYER. */
int arc_coop_live_pad_removed(arc_coop_live *L, arc_coop_session *s,
                              int32_t instance_id, const arc_coop_world *w);

/* Feed one abstract input event. Only the left stick (ARC_EV_PAD_AXIS LX/LY) and
 * the dpad (ARC_EV_PAD_BUTTON dpad codes) update the move state, keyed by
 * e->device = player slot; every other event is ignored. */
void arc_coop_live_feed(arc_coop_live *L, const arc_input_event *e);

/* Current per-tick move intent for a player: the deadzone-gated stick folded
 * with the dpad (a held dpad direction overrides the stick on that axis; both
 * opposite directions cancel to 0). dx,dy each in [-1,1] (8-dir). */
arc_coop_move arc_coop_live_move(const arc_coop_live *L, int player);

#endif /* ARCPORT_COOP_LIVE_INPUT_H */
