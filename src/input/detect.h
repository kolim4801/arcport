/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Hardware detection policy + couch-co-op pad assignment (B-007, D-010/D-011/D-018, D-039).
 *
 * Pure policy over a device-inventory struct: it decides the installer's
 * question-2 default input mode and which inputs are co-active, and it assigns
 * physical pads to players P1/P2 with stable hotplug handling. No SDL here; the
 * platform layer fills the inventory/roster from SDL enumeration. */
#ifndef ARCPORT_INPUT_DETECT_H
#define ARCPORT_INPUT_DETECT_H
#include <stdint.h>
#include "input/action.h" /* ARC_PLAYER_COUNT */

/* Snapshot of attached input hardware (filled by the platform layer). */
typedef struct {
    int pads;     /* number of game pads attached */
    int touch;    /* touchscreen present (0/1) */
    int keyboard; /* keyboard present (0/1) */
    int mouse;    /* mouse present (0/1) */
} arc_device_inventory;

/* Installer question-2 primary mode (D-010). */
typedef enum {
    ARC_MODE_MKB = 0,   /* mouse + keyboard */
    ARC_MODE_CONTROLLER,
    ARC_MODE_TOUCH
} arc_input_mode;

/* Decision: the primary mode plus a bitmask of co-active modes (D-018: modes are
 * not mutually exclusive; the handheld runs controller primary + touch active). */
typedef struct {
    arc_input_mode primary;
    unsigned       coactive; /* bitmask of (1u << arc_input_mode) */
} arc_mode_decision;

/* Compute the default input mode + co-active set from the inventory (D-011 table).
 *   touch + pad -> controller (touch co-active)
 *   pad only    -> controller
 *   touch only  -> touch
 *   neither     -> mouse+keyboard
 * mouse/keyboard, when present, are always co-active (they never hurt). */
arc_mode_decision arc_detect_decide(const arc_device_inventory *inv);

/* --- couch co-op pad roster (2 players) --------------------------------------
 * Maps opaque pad instance ids (SDL joystick instance id, or any stable int) to
 * players. Assignment is lowest-free-slot so P1 fills first; removing P1's pad
 * frees its slot without renumbering P2 (stable: P2 keeps controlling its
 * companion across a P1 hotplug, D-012/D-024). */
#define ARC_INPUT_NO_PLAYER (-1)

typedef struct {
    int32_t pad_id[ARC_PLAYER_COUNT]; /* instance id per player, or -1 */
} arc_pad_roster;

void arc_pad_roster_init(arc_pad_roster *r);

/* Register an attached pad. Returns the player index it took (0/1), or
 * ARC_INPUT_NO_PLAYER if both slots are full or the id is already assigned. */
int arc_pad_roster_add(arc_pad_roster *r, int32_t instance_id);

/* Remove a detached pad. Returns the freed player index, or ARC_INPUT_NO_PLAYER
 * if the id was not assigned. */
int arc_pad_roster_remove(arc_pad_roster *r, int32_t instance_id);

/* Player controlling this pad, or ARC_INPUT_NO_PLAYER. */
int arc_pad_roster_player_of(const arc_pad_roster *r, int32_t instance_id);

/* Count of assigned pads. */
int arc_pad_roster_count(const arc_pad_roster *r);

#endif /* ARCPORT_INPUT_DETECT_H */
