/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/gpu_async.h"
#include "platform/gpu_upscale.h"

#include <stdlib.h>
#include <string.h>

typedef struct arc_gpu_async_job {
    arc_gpu_async_result result;
    uint32_t *src;
} arc_gpu_async_job;

struct arc_gpu_async {
    SDL_mutex *mu;
    SDL_cond *cv;
    SDL_Thread *thread;
    uint64_t gen;
    int stop;
    int in_flight;
    arc_gpu_async_job jobs[ARC_GPU_ASYNC_QUEUE_CAP];
    unsigned int job_head, job_count;
    arc_gpu_async_result done[ARC_GPU_ASYNC_QUEUE_CAP];
    unsigned int done_head, done_count;
};

/* The caller holds mu, or the worker has already stopped. */
static void clear_queues(arc_gpu_async *a)
{
    while (a->job_count != 0u) {
        free(a->jobs[a->job_head].src);
        a->job_head = (a->job_head + 1u) % ARC_GPU_ASYNC_QUEUE_CAP;
        --a->job_count;
    }
    while (a->done_count != 0u) {
        free(a->done[a->done_head].px_2x);
        a->done_head = (a->done_head + 1u) % ARC_GPU_ASYNC_QUEUE_CAP;
        --a->done_count;
    }
}

static int worker(void *arg)
{
    arc_gpu_async *a = arg;
    SDL_LockMutex(a->mu);
    for (;;) {
        arc_gpu_async_job job;
        uint32_t *dst;
        size_t pixels;
        while (!a->stop && (a->job_count == 0u ||
                            a->done_count >= ARC_GPU_ASYNC_QUEUE_CAP))
            SDL_CondWait(a->cv, a->mu);
        if (a->stop)
            break;
        job = a->jobs[a->job_head];
        a->job_head = (a->job_head + 1u) % ARC_GPU_ASYNC_QUEUE_CAP;
        --a->job_count;
        a->in_flight = 1;
        SDL_UnlockMutex(a->mu);

        pixels = (size_t)job.result.w * (size_t)job.result.h;
        dst = malloc(pixels * 4u * sizeof(*dst));
        if (dst != NULL) {
            if (job.result.mode == 1u)
                arc_gpu_upscale_scale2x(job.src, job.result.w, job.result.h, dst);
            else
                arc_gpu_upscale_xbrz2x(job.src, job.result.w, job.result.h, dst);
        }
        free(job.src);

        SDL_LockMutex(a->mu);
        a->in_flight = 0;
        if (a->stop || job.result.cache_gen != a->gen) {
            free(dst);
        } else {
            unsigned int tail = (a->done_head + a->done_count) % ARC_GPU_ASYNC_QUEUE_CAP;
            job.result.px_2x = dst;
            a->done[tail] = job.result;
            ++a->done_count;
        }
    }
    SDL_UnlockMutex(a->mu);
    return 0;
}

arc_gpu_async *arc_gpu_async_create(void)
{
    arc_gpu_async *a = calloc(1, sizeof(*a));
    if (a == NULL)
        return NULL;
    a->mu = SDL_CreateMutex();
    if (a->mu == NULL) {
        free(a);
        return NULL;
    }
    a->cv = SDL_CreateCond();
    if (a->cv == NULL) {
        SDL_DestroyMutex(a->mu);
        free(a);
        return NULL;
    }
    a->thread = SDL_CreateThread(worker, "arc-gpu-async", a);
    if (a->thread == NULL) {
        SDL_DestroyCond(a->cv);
        SDL_DestroyMutex(a->mu);
        free(a);
        return NULL;
    }
    return a;
}

void arc_gpu_async_destroy(arc_gpu_async *a)
{
    if (a == NULL)
        return;
    SDL_LockMutex(a->mu);
    a->stop = 1;
    SDL_CondSignal(a->cv);
    SDL_UnlockMutex(a->mu);
    SDL_WaitThread(a->thread, NULL);
    clear_queues(a);
    SDL_DestroyCond(a->cv);
    SDL_DestroyMutex(a->mu);
    free(a);
}

void arc_gpu_async_invalidate(arc_gpu_async *a)
{
    if (a == NULL)
        return;
    SDL_LockMutex(a->mu);
    ++a->gen;
    clear_queues(a);
    SDL_CondSignal(a->cv);
    SDL_UnlockMutex(a->mu);
}

uint64_t arc_gpu_async_gen(arc_gpu_async *a)
{
    uint64_t gen;
    if (a == NULL)
        return 0;
    SDL_LockMutex(a->mu);
    gen = a->gen;
    SDL_UnlockMutex(a->mu);
    return gen;
}

int arc_gpu_async_enqueue(arc_gpu_async *a, uint64_t art_path_id,
                          uint32_t frame, uint8_t pal_id, uint16_t w,
                          uint16_t h, uint8_t mode, const uint32_t *src_px)
{
    size_t pixels, bytes;
    uint32_t *copy;
    arc_gpu_async_job *job;
    unsigned int tail;
    if (a == NULL || src_px == NULL || w == 0u || h == 0u ||
        w > UINT16_MAX / 2u || h > UINT16_MAX / 2u ||
        (mode != 1u && mode != 2u))
        return 0;
    if ((size_t)w > SIZE_MAX / (size_t)h)
        return 0;
    pixels = (size_t)w * (size_t)h;
    if (pixels > SIZE_MAX / (4u * sizeof(*copy)))
        return 0;
    bytes = pixels * sizeof(*copy);
    copy = malloc(bytes);
    if (copy == NULL)
        return 0;
    memcpy(copy, src_px, bytes);
    SDL_LockMutex(a->mu);
    if (a->stop || a->job_count == ARC_GPU_ASYNC_QUEUE_CAP) {
        SDL_UnlockMutex(a->mu);
        free(copy);
        return 0;
    }
    tail = (a->job_head + a->job_count) % ARC_GPU_ASYNC_QUEUE_CAP;
    job = &a->jobs[tail];
    job->result.cache_gen = a->gen;
    job->result.art_path_id = art_path_id;
    job->result.frame = frame;
    job->result.pal_id = pal_id;
    job->result.w = w;
    job->result.h = h;
    job->result.tex_w = (uint16_t)(w * 2u);
    job->result.tex_h = (uint16_t)(h * 2u);
    job->result.mode = mode;
    job->result.px_2x = NULL;
    job->src = copy;
    ++a->job_count;
    SDL_CondSignal(a->cv);
    SDL_UnlockMutex(a->mu);
    return 1;
}

int arc_gpu_async_pop_done(arc_gpu_async *a, arc_gpu_async_result *out)
{
    if (a == NULL || out == NULL)
        return 0;
    SDL_LockMutex(a->mu);
    while (a->done_count != 0u) {
        arc_gpu_async_result result = a->done[a->done_head];
        a->done_head = (a->done_head + 1u) % ARC_GPU_ASYNC_QUEUE_CAP;
        --a->done_count;
        SDL_CondSignal(a->cv);
        if (result.cache_gen == a->gen) {
            *out = result;
            SDL_UnlockMutex(a->mu);
            return 1;
        }
        free(result.px_2x);
    }
    SDL_UnlockMutex(a->mu);
    return 0;
}

int arc_gpu_async_pending_count(arc_gpu_async *a)
{
    int count;
    if (a == NULL)
        return 0;
    SDL_LockMutex(a->mu);
    count = (int)a->job_count + a->in_flight + (int)a->done_count;
    SDL_UnlockMutex(a->mu);
    return count;
}
