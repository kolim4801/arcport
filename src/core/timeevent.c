/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/timeevent.h"
#include <stdlib.h>
#include <string.h>

static inline bool arc_timeevent_less(const arc_timeevent *a, const arc_timeevent *b)
{
    if (a->fire_key != b->fire_key) {
        return a->fire_key < b->fire_key;
    }
    /* Stable tie-break (§4.2): insertion order via sequence counter.
     * Cites docs/spec/timing-model.md §4.2, UNVERIFIED (B-071, S2d). */
    return a->seq < b->seq;
}

static void arc_timeevent_sift_up(arc_timeevent_queue *q, uint32_t idx)
{
    arc_timeevent item = q->events[idx];
    while (idx > 0) {
        uint32_t parent = (idx - 1) / 2;
        if (arc_timeevent_less(&item, &q->events[parent])) {
            q->events[idx] = q->events[parent];
            idx = parent;
        } else {
            break;
        }
    }
    q->events[idx] = item;
}

static void arc_timeevent_sift_down(arc_timeevent_queue *q, uint32_t idx)
{
    arc_timeevent item = q->events[idx];
    uint32_t half = q->count / 2;
    while (idx < half) {
        uint32_t left = 2 * idx + 1;
        uint32_t right = left + 1;
        uint32_t best = left;
        if (right < q->count && arc_timeevent_less(&q->events[right], &q->events[left])) {
            best = right;
        }
        if (arc_timeevent_less(&q->events[best], &item)) {
            q->events[idx] = q->events[best];
            idx = best;
        } else {
            break;
        }
    }
    q->events[idx] = item;
}

static void arc_timeevent_heapify(arc_timeevent_queue *q)
{
    if (q->count <= 1) return;
    for (int32_t i = (int32_t)(q->count / 2) - 1; i >= 0; --i) {
        arc_timeevent_sift_down(q, (uint32_t)i);
    }
}

int arc_timeevent_queue_init(arc_timeevent_queue *q, uint32_t capacity)
{
    if (!q) return ARC_TIMEEVENT_EINVAL;
    if (capacity == 0) capacity = ARC_TIMEEVENT_DEFAULT_CAPACITY;

    q->events = (arc_timeevent *)malloc(capacity * sizeof(arc_timeevent));
    if (!q->events) return ARC_TIMEEVENT_ENOMEM;

    q->capacity = capacity;
    q->count = 0;
    q->next_seq = 1;
    q->next_handle = 1;
    q->owns_memory = true;
    return ARC_TIMEEVENT_OK;
}

int arc_timeevent_queue_init_buf(arc_timeevent_queue *q, arc_timeevent *buf, uint32_t capacity)
{
    if (!q || !buf || capacity == 0) return ARC_TIMEEVENT_EINVAL;

    q->events = buf;
    q->capacity = capacity;
    q->count = 0;
    q->next_seq = 1;
    q->next_handle = 1;
    q->owns_memory = false;
    return ARC_TIMEEVENT_OK;
}

void arc_timeevent_queue_destroy(arc_timeevent_queue *q)
{
    if (!q) return;
    if (q->owns_memory && q->events) {
        free(q->events);
    }
    q->events = NULL;
    q->capacity = 0;
    q->count = 0;
    q->owns_memory = false;
}

static bool arc_timeevent_has_handle(const arc_timeevent_queue *q, uint32_t handle)
{
    if (!q || handle == 0) return false;
    for (uint32_t i = 0; i < q->count; ++i) {
        if (q->events[i].handle == handle) {
            return true;
        }
    }
    return false;
}

static uint32_t arc_timeevent_alloc_handle(arc_timeevent_queue *q)
{
    uint32_t handle = q->next_handle;
    if (handle == 0) handle = 1;
    while (arc_timeevent_has_handle(q, handle)) {
        handle++;
        if (handle == 0) handle = 1;
    }
    q->next_handle = handle + 1;
    if (q->next_handle == 0) q->next_handle = 1;
    return handle;
}

int arc_timeevent_enqueue(arc_timeevent_queue *q,
                         uint64_t fire_key,
                         uint32_t kind,
                         uint32_t object_id,
                         const void *payload,
                         uint32_t payload_len,
                         uint32_t *out_handle)
{
    if (!q || !q->events) return ARC_TIMEEVENT_EINVAL;
    if (q->count >= q->capacity) return ARC_TIMEEVENT_ENOMEM;
    if (payload_len > ARC_TIMEEVENT_PAYLOAD_MAX) return ARC_TIMEEVENT_EINVAL;
    if (!payload && payload_len > 0) return ARC_TIMEEVENT_EINVAL;

    uint32_t handle = arc_timeevent_alloc_handle(q);

    uint32_t idx = q->count++;
    arc_timeevent *ev = &q->events[idx];
    ev->fire_key = fire_key;
    ev->seq = q->next_seq++;
    ev->handle = handle;
    ev->object_id = object_id;
    ev->kind = kind;
    ev->payload_len = payload_len;
    memset(ev->payload, 0, sizeof(ev->payload));
    if (payload && payload_len > 0) {
        memcpy(ev->payload, payload, payload_len);
    }

    arc_timeevent_sift_up(q, idx);
    if (out_handle) *out_handle = handle;
    return ARC_TIMEEVENT_OK;
}

int arc_timeevent_cancel_by_handle(arc_timeevent_queue *q, uint32_t handle)
{
    if (!q || handle == 0 || q->count == 0) return 0;
    for (uint32_t i = 0; i < q->count; ++i) {
        if (q->events[i].handle == handle) {
            uint32_t last = --q->count;
            if (i < last) {
                q->events[i] = q->events[last];
                if (i > 0 && arc_timeevent_less(&q->events[i], &q->events[(i - 1) / 2])) {
                    arc_timeevent_sift_up(q, i);
                } else {
                    arc_timeevent_sift_down(q, i);
                }
            }
            return 1;
        }
    }
    return 0;
}

uint32_t arc_timeevent_cancel_by_object(arc_timeevent_queue *q, uint32_t object_id)
{
    if (!q || object_id == 0 || q->count == 0) return 0;
    uint32_t removed = 0;
    uint32_t write = 0;
    for (uint32_t read = 0; read < q->count; ++read) {
        if (q->events[read].object_id == object_id) {
            removed++;
        } else {
            if (write != read) {
                q->events[write] = q->events[read];
            }
            write++;
        }
    }
    if (removed > 0) {
        q->count = write;
        arc_timeevent_heapify(q);
    }
    return removed;
}

uint32_t arc_timeevent_cancel_by_kind(arc_timeevent_queue *q, uint32_t kind)
{
    if (!q || q->count == 0) return 0;
    uint32_t removed = 0;
    uint32_t write = 0;
    for (uint32_t read = 0; read < q->count; ++read) {
        if (q->events[read].kind == kind) {
            removed++;
        } else {
            if (write != read) {
                q->events[write] = q->events[read];
            }
            write++;
        }
    }
    if (removed > 0) {
        q->count = write;
        arc_timeevent_heapify(q);
    }
    return removed;
}

uint32_t arc_timeevent_drain(arc_timeevent_queue *q,
                             uint64_t current_key,
                             uint32_t max_drain,
                             arc_timeevent_handler_fn handler,
                             void *user)
{
    if (!q || !q->events || q->count == 0 || !handler) return 0;
    uint32_t dispatched = 0;
    while (q->count > 0) {
        if (q->events[0].fire_key > current_key) {
            /* Next event is not due yet. */
            break;
        }
        if (max_drain > 0 && dispatched >= max_drain) {
            /* Reached the per-tick drain budget (§4.5/§9).
             * Remaining due events stay in the queue for the next tick. */
            break;
        }

        arc_timeevent ev = q->events[0];
        uint32_t last = --q->count;
        if (last > 0) {
            q->events[0] = q->events[last];
            arc_timeevent_sift_down(q, 0);
        }

        handler(&ev, user);
        dispatched++;
    }
    return dispatched;
}

uint32_t arc_timeevent_count(const arc_timeevent_queue *q)
{
    return q ? q->count : 0;
}

const arc_timeevent *arc_timeevent_peek(const arc_timeevent_queue *q)
{
    if (!q || q->count == 0) return NULL;
    return &q->events[0];
}

static int arc_timeevent_sort_cmp(const void *a, const void *b)
{
    const arc_timeevent * const *ea = (const arc_timeevent * const *)a;
    const arc_timeevent * const *eb = (const arc_timeevent * const *)b;
    if ((*ea)->fire_key != (*eb)->fire_key) {
        return ((*ea)->fire_key < (*eb)->fire_key) ? -1 : 1;
    }
    if ((*ea)->seq != (*eb)->seq) {
        return ((*ea)->seq < (*eb)->seq) ? -1 : 1;
    }
    return 0;
}

int arc_timeevent_save_pending(const arc_timeevent_queue *q,
                               uint64_t now_key,
                               arc_timeevent_save_hook save_hook,
                               void *user)
{
    if (!q || !save_hook) return ARC_TIMEEVENT_EINVAL;
    if (q->count == 0) return ARC_TIMEEVENT_OK;

    const arc_timeevent *stack_ptrs[64];
    const arc_timeevent **ptrs = stack_ptrs;
    if (q->count > sizeof(stack_ptrs) / sizeof(stack_ptrs[0])) {
        ptrs = (const arc_timeevent **)malloc(q->count * sizeof(const arc_timeevent *));
        if (!ptrs) return ARC_TIMEEVENT_ENOMEM;
    }

    for (uint32_t i = 0; i < q->count; ++i) {
        ptrs[i] = &q->events[i];
    }

    qsort(ptrs, q->count, sizeof(const arc_timeevent *), arc_timeevent_sort_cmp);

    int rc = ARC_TIMEEVENT_OK;
    for (uint32_t i = 0; i < q->count; ++i) {
        const arc_timeevent *ev = ptrs[i];
        int64_t relative_to_now = (int64_t)(ev->fire_key - now_key);
        rc = save_hook(ev, ev->fire_key, relative_to_now, user);
        if (rc != 0) break;
    }

    if (ptrs != stack_ptrs) {
        free(ptrs);
    }
    return rc;
}

int arc_timeevent_load_rebase(arc_timeevent_queue *q,
                              uint32_t handle,
                              uint32_t kind,
                              uint32_t object_id,
                              const void *payload,
                              uint32_t payload_len,
                              arc_timeevent_rebase_mode mode,
                              uint64_t fire_val,
                              const arc_gametime *gt,
                              const arc_clock *clk)
{
    if (!q || !q->events) return ARC_TIMEEVENT_EINVAL;
    if (q->count >= q->capacity) return ARC_TIMEEVENT_ENOMEM;
    if (payload_len > ARC_TIMEEVENT_PAYLOAD_MAX) return ARC_TIMEEVENT_EINVAL;
    if (!payload && payload_len > 0) return ARC_TIMEEVENT_EINVAL;

    uint64_t now_ms = gt ? arc_gametime_now_ms(gt, clk) : 0;
    uint64_t fire_key = 0;
    switch (mode) {
    case ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY:
        fire_key = fire_val;
        break;
    case ARC_TIMEEVENT_REBASE_RELATIVE_MS:
        if (fire_val > UINT64_MAX - now_ms) return ARC_TIMEEVENT_EINVAL;
        fire_key = now_ms + fire_val;
        break;
    case ARC_TIMEEVENT_REBASE_RELATIVE_MIN:
        {
            uint32_t ms_per_min = (gt && gt->cfg.ms_per_minute > 0) ?
                                  gt->cfg.ms_per_minute : ARC_GAMETIME_MS_PER_MINUTE_UNVERIFIED;
            if (ms_per_min > 0 && fire_val > UINT64_MAX / (uint64_t)ms_per_min) {
                return ARC_TIMEEVENT_EINVAL;
            }
            uint64_t delta_ms = fire_val * (uint64_t)ms_per_min;
            if (delta_ms > UINT64_MAX - now_ms) return ARC_TIMEEVENT_EINVAL;
            fire_key = now_ms + delta_ms;
        }
        break;
    default:
        return ARC_TIMEEVENT_EINVAL;
    }

    uint32_t event_handle = handle;
    if (event_handle == 0) {
        event_handle = arc_timeevent_alloc_handle(q);
    } else {
        if (arc_timeevent_has_handle(q, event_handle)) {
            return ARC_TIMEEVENT_EINVAL;
        }
        if (event_handle >= q->next_handle) {
            q->next_handle = event_handle + 1;
            if (q->next_handle == 0) q->next_handle = 1;
        }
    }

    uint32_t idx = q->count++;
    arc_timeevent *ev = &q->events[idx];
    ev->fire_key = fire_key;
    ev->seq = q->next_seq++;
    ev->handle = event_handle;
    ev->object_id = object_id;
    ev->kind = kind;
    ev->payload_len = payload_len;
    memset(ev->payload, 0, sizeof(ev->payload));
    if (payload && payload_len > 0) {
        memcpy(ev->payload, payload, payload_len);
    }

    arc_timeevent_sift_up(q, idx);
    return ARC_TIMEEVENT_OK;
}
