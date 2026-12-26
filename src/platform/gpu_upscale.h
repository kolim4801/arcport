/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_GPU_UPSCALE_H
#define ARCPORT_GPU_UPSCALE_H

#include <stdint.h>

/* Read w*h ARGB8888 pixels and write a separate (2*w)*(2*h) image. */
void arc_gpu_upscale_scale2x(const uint32_t *src, uint32_t w, uint32_t h, uint32_t *dst);
void arc_gpu_upscale_xbrz2x(const uint32_t *src, uint32_t w, uint32_t h, uint32_t *dst);

#endif /* ARCPORT_GPU_UPSCALE_H */
