/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Script-created map objects (ARC-06, audit #1 part 2).
 *
 * arc_objact_table is the engine-side object registry behind SAT 52
 * CreateObject: a zero-heap, fixed-capacity table of REAL world objects a
 * script spawned. Every entry has a stable handle (ARC_OBJACT_HANDLE_BASE |
 * gen<<8 | slot) that later VM actions (Teleport 44, Destroy 68, object-flag
 * writes, ChangeArtNum 59, PlaySoundOn 83) can reference — a spawned object
 * is referencable, movable, flaggable and destroyable like any map object.
 *
 * Generational handles: destroying an object retires its slot; the next
 * spawn in that slot bumps the generation, so a stale handle can never alias
 * the new object (find fails instead — fail-closed, no guessed target).
 *
 * The table stores engine truth only (position, prototype, art id, REAL
 * ArcNET ObjectFlags bits from map/objfield.h). No game data, no heap. */
#ifndef ARCPORT_GAME_OBJACT_H
#define ARCPORT_GAME_OBJACT_H

#include <stdint.h>

#define ARC_OBJACT_MAX         64
#define ARC_OBJACT_HANDLE_BASE 0x70000000u
/* Handle layout: base | generation<<6 | slot (slot < 64). The 22-bit
 * generation makes stale-handle aliasing impossible in practice; when a
 * slot's generation is EXHAUSTED (ARC_OBJACT_MAX_GEN recycles) the slot is
 * retired for good (fail-safe, never reused) instead of wrapping. */
#define ARC_OBJACT_MAX_GEN     0x003FFFFFu
#define ARC_OBJACT_HANDLE(x)   ((uint32_t)(x) >= ARC_OBJACT_HANDLE_BASE && \
                                ((uint32_t)(x) & 0x3Fu) < ARC_OBJACT_MAX)

typedef struct {
    uint8_t  active;      /* 1 = live world object                            */
    uint32_t gen;         /* generation stamp (stale-handle rejection)        */
    int32_t  handle;      /* ARC_OBJACT_HANDLE_BASE | gen<<6 | slot           */
    int32_t  proto_id;    /* prototype number the script named (SAT 52 arg 0) */
    uint32_t art_id;      /* resolved art id (0 = not drawable)               */
    uint32_t object_type; /* map object type resolved by the spawn host       */
    int32_t  tx, ty;      /* world tile position                              */
    uint32_t flags;       /* ARC_OBJ_FLAG_* bits (map/objfield.h)             */
    uint8_t  locked;      /* SAT 53 SetLockState (no ArcNET flag bit exists)  */
    int32_t  map_slot;    /* mirror index in the scene mob list (-1 = none)   */
} arc_objact_obj;

typedef struct {
    arc_objact_obj objs[ARC_OBJACT_MAX];
    /* census (ARC-06: never skip silently — these counters are asserted by
     * tests and surfaced through the campaign telemetry) */
    unsigned long spawned;
    unsigned long destroyed;
    unsigned long teleports;
    unsigned long flag_writes;
    unsigned long art_changes;
    unsigned long sounds_played;
} arc_objact_table;

/* Zero the table (no live objects, empty census). */
void arc_objact_init(arc_objact_table *t);

/* Spawn a real object at (tx,ty). Returns the new handle, or 0 when the
 * table is full / args are invalid (fail-closed: nothing is created). */
int32_t arc_objact_spawn(arc_objact_table *t, int32_t proto_id, uint32_t art_id,
                         int32_t tx, int32_t ty);

/* Slot index for a live handle, or -1 (unknown/destroyed/stale generation). */
int arc_objact_find(const arc_objact_table *t, int32_t handle);

/* Copy out a live object. Returns 0 on success, -1 when not found. */
int arc_objact_get(const arc_objact_table *t, int32_t handle, arc_objact_obj *out);

/* Destroy: retires the object (flags keep ARC_OBJ_FLAG_DESTROYED). The slot
 * may be reused later under a new generation. 0 = ok, -1 = no such object. */
int arc_objact_destroy(arc_objact_table *t, int32_t handle);

/* Teleport (SAT 44/102): move a live object to (tx,ty). 0 = ok, -1. */
int arc_objact_teleport(arc_objact_table *t, int32_t handle, int32_t tx, int32_t ty);

/* Set/clear REAL ObjectFlags bits: flags = (flags | set_mask) & ~clear_mask.
 * clear is applied after set (set wins overlapping bits). 0 = ok, -1. */
int arc_objact_set_flags(arc_objact_table *t, int32_t handle,
                         uint32_t set_mask, uint32_t clear_mask);

/* Toggle REAL ObjectFlags bits (XOR). 0 = ok, -1. */
int arc_objact_toggle_flags(arc_objact_table *t, int32_t handle, uint32_t mask);

/* SetLockState (SAT 53): dedicated lock model — no ArcNET ObjectFlags bit
 * for container locks exists, so this is a real field, never a guessed bit.
 * 0 = ok, -1 = no such object. */
int arc_objact_set_locked(arc_objact_table *t, int32_t handle, int locked);

/* ChangeArtNum (SAT 59). 0 = ok, -1. */
int arc_objact_change_art(arc_objact_table *t, int32_t handle, uint32_t art_id);

/* PlaySoundOn (SAT 83) census — no audio device here, hosts mirror the call
 * to their mixer. 0 = ok (object live), -1. */
int arc_objact_note_sound(arc_objact_table *t, int32_t handle);

/* Number of live objects. */
int arc_objact_count(const arc_objact_table *t);

#endif /* ARCPORT_GAME_OBJACT_H */
