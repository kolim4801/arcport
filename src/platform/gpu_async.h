/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_GPU_ASYNC_H
#define ARCPORT_GPU_ASYNC_H

#include <SDL.h>
#include <stdint.h>
#include <stddef.h>

#define ARC_GPU_ASYNC_QUEUE_CAP 256u

typedef struct arc_gpu_async_result {
    uint64_t cache_gen;
    uint64_t art_path_id;
    uint32_t frame;
    uint8_t pal_id;
    uint16_t w, h;
    uint16_t tex_w, tex_h;
    uint8_t mode;
    /* Caller owns this buffer after a successful pop and must free it. */
    uint32_t *px_2x;
} arc_gpu_async_result;

typedef struct arc_gpu_async arc_gpu_async;

arc_gpu_async *arc_gpu_async_create(void);
void arc_gpu_async_destroy(arc_gpu_async *a);
void arc_gpu_async_invalidate(arc_gpu_async *a);
uint64_t arc_gpu_async_gen(arc_gpu_async *a);
int arc_gpu_async_enqueue(arc_gpu_async *a, uint64_t art_path_id,
                          uint32_t frame, uint8_t pal_id, uint16_t w,
                          uint16_t h, uint8_t mode, const uint32_t *src_px);
int arc_gpu_async_pop_done(arc_gpu_async *a, arc_gpu_async_result *out);
int arc_gpu_async_pending_count(arc_gpu_async *a);

#endif /* ARCPORT_GPU_ASYNC_H */
