/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Priority TimeEvent queue for scheduled and deferred game events (SA-12, B-092).
 *
 * Implements the buildable TimeEvent queue of docs/spec/timing-model.md §3, §4, §8, §9:
 * - Integer-keyed priority queue by fire time (binary min-heap, earliest first).
 * - Stable tie-break (§4.2): insertion order using a strictly monotonic sequence counter
 *   (UNVERIFIED B-071, spike S2d).
 * - Cancellation by handle or object (§3.3).
 * - Capped per-tick drain where leftover events stay queued (§4.5, §9).
 * - Fixed-capacity storage allocated once (zero per-tick heap, VIM1S lean R11).
 * - Event kinds left opaque (kind id + payload, §3.2 UNVERIFIED B-071).
 * - Save/load hooks per §8: save pending events; load seeds/rebases events onto
 *   the live game-time key.
 *
 * Integer-only, float-free, libc-only, deterministic (D-025/D-026). Error codes
 * not aborts. */
#ifndef ARCPORT_TIMEEVENT_H
#define ARCPORT_TIMEEVENT_H

#include <stdint.h>
#include <stdbool.h>
#include "core/gametime.h"

/* Error codes (error codes not aborts). */
#define ARC_TIMEEVENT_OK       0
#define ARC_TIMEEVENT_ENOMEM  -1
#define ARC_TIMEEVENT_EINVAL  -2
#define ARC_TIMEEVENT_ENOENT  -3

/* Maximum opaque payload bytes per TimeEvent (§3.1, §3.2 UNVERIFIED). */
#define ARC_TIMEEVENT_PAYLOAD_MAX 32u

/* Default capacity for pre-allocated TimeEvent queue heap (§9). */
#define ARC_TIMEEVENT_DEFAULT_CAPACITY 1024u

/* UNVERIFIED (B-071, spike S2c): inferred TimeEvent kind identifiers (§3.2).
 * Event kinds are kept opaque in the queue (kind id + payload). These symbolic
 * IDs reflect the inferred categories from engine module names without guessing
 * native enumeration values. */
#define ARC_TIMEEVENT_KIND_SCRIPT_CALL   1u
#define ARC_TIMEEVENT_KIND_ANIM_STEP     2u
#define ARC_TIMEEVENT_KIND_SPELL_EXPIRE  3u
#define ARC_TIMEEVENT_KIND_POISON_HEAL   4u
#define ARC_TIMEEVENT_KIND_AI_SCHEDULE   5u
#define ARC_TIMEEVENT_KIND_FADE_SLIDE    6u
#define ARC_TIMEEVENT_KIND_MONSTER_GEN   7u
#define ARC_TIMEEVENT_KIND_WORLDMAP_ENC  8u

/* TimeEvent record (§3.1).
 * All types integer-only, float-free (D-025/D-026). */
typedef struct {
    uint64_t fire_key;    /* Canonical game-time fire time (earliest first) */
    uint64_t seq;         /* Monotonic enqueue sequence number for stable tie-break (§4.2) */
    uint32_t handle;      /* Unique non-zero handle for cancellation (§3.3) */
    uint32_t object_id;   /* Associated object id (or 0 if none) for object cancellation (§3.3) */
    uint32_t kind;        /* Opaque event kind id (§3.2 UNVERIFIED -> B-071) */
    uint32_t payload_len; /* Number of valid bytes in payload (<= ARC_TIMEEVENT_PAYLOAD_MAX) */
    uint8_t  payload[ARC_TIMEEVENT_PAYLOAD_MAX]; /* Opaque event payload */
} arc_timeevent;

/* Priority queue for TimeEvents implemented as a binary min-heap over a
 * pre-allocated contiguous array (zero per-tick heap, §9). */
typedef struct {
    arc_timeevent *events;      /* Heap array */
    uint32_t       capacity;    /* Maximum capacity allocated once */
    uint32_t       count;       /* Currently pending events */
    uint64_t       next_seq;    /* Next sequence number for stable tie-break */
    uint32_t       next_handle; /* Next handle to assign (>0) */
    bool           owns_memory; /* True if events array was malloc'd by queue_init */
} arc_timeevent_queue;

/* Event handler callback for draining events.
 * Handlers may enqueue new events into the queue during dispatch (re-entrancy, §4.5).
 * Returns 0 on success, or non-zero to report handler status. */
typedef int (*arc_timeevent_handler_fn)(const arc_timeevent *ev, void *user);

/* Save hook callback for exporting pending events (§8).
 * relative_to_now: (fire_key - now_key) in canonical units. */
typedef int (*arc_timeevent_save_hook)(const arc_timeevent *ev,
                                       uint64_t fire_key,
                                       int64_t relative_to_now,
                                       void *user);

/* Rebase modes for loading saved events onto the live game-time key (§8). */
typedef enum {
    ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY = 0, /* fire_val is an absolute game-time key */
    ARC_TIMEEVENT_REBASE_RELATIVE_MS  = 1, /* fire_val is ms relative to live now_key */
    ARC_TIMEEVENT_REBASE_RELATIVE_MIN = 2, /* fire_val is minutes relative to live now_key */
} arc_timeevent_rebase_mode;

/* Initialise the queue with dynamic allocation (allocated once, freed on destroy). */
int arc_timeevent_queue_init(arc_timeevent_queue *q, uint32_t capacity);

/* Initialise the queue using caller-provided buffer (zero heap, zero malloc). */
int arc_timeevent_queue_init_buf(arc_timeevent_queue *q, arc_timeevent *buf, uint32_t capacity);

/* Destroy the queue and free heap memory if owned. */
void arc_timeevent_queue_destroy(arc_timeevent_queue *q);

/* Enqueue a TimeEvent into the priority queue (§3.1).
 * Returns ARC_TIMEEVENT_OK (0) on success, or ARC_TIMEEVENT_ENOMEM if full.
 * If out_handle is non-NULL, stores the assigned unique handle. */
int arc_timeevent_enqueue(arc_timeevent_queue *q,
                         uint64_t fire_key,
                         uint32_t kind,
                         uint32_t object_id,
                         const void *payload,
                         uint32_t payload_len,
                         uint32_t *out_handle);

/* Cancel an event by handle (§3.3). Returns 1 if cancelled, 0 if not found. */
int arc_timeevent_cancel_by_handle(arc_timeevent_queue *q, uint32_t handle);

/* Cancel all events associated with object_id (§3.3). Returns count cancelled. */
uint32_t arc_timeevent_cancel_by_object(arc_timeevent_queue *q, uint32_t object_id);

/* Cancel all events matching kind. Returns count cancelled. */
uint32_t arc_timeevent_cancel_by_kind(arc_timeevent_queue *q, uint32_t kind);

/* Drain due events up to current_key (§4.1, §4.5, §9).
 * Dispatches at most max_drain events (0 = unlimited / up to count).
 * Leftover due events stay queued and dispatch on subsequent ticks.
 * Returns the number of events dispatched. */
uint32_t arc_timeevent_drain(arc_timeevent_queue *q,
                             uint64_t current_key,
                             uint32_t max_drain,
                             arc_timeevent_handler_fn handler,
                             void *user);

/* Accessors */
uint32_t arc_timeevent_count(const arc_timeevent_queue *q);
const arc_timeevent *arc_timeevent_peek(const arc_timeevent_queue *q);

/* Save hook per §8: exports pending events in canonical (fire_key, seq) order
 * without mutating queue. */
int arc_timeevent_save_pending(const arc_timeevent_queue *q,
                               uint64_t now_key,
                               arc_timeevent_save_hook save_hook,
                               void *user);

/* Load hook per §8: loads a saved event and rebases onto the live game-time key. */
int arc_timeevent_load_rebase(arc_timeevent_queue *q,
                              uint32_t handle,
                              uint32_t kind,
                              uint32_t object_id,
                              const void *payload,
                              uint32_t payload_len,
                              arc_timeevent_rebase_mode mode,
                              uint64_t fire_val,
                              const arc_gametime *gt,
                              const arc_clock *clk);

#endif
