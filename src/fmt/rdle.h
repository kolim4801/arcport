/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Little-endian byte-wise integer reads, shared by the src/fmt/ readers.
 * Header-only, no allocation, no alignment assumptions (reads byte by byte so a
 * misaligned buffer offset is safe on every arch, D-026). Callers bounds-check
 * before reading; these helpers never do. */
#ifndef ARCPORT_FMT_RDLE_H
#define ARCPORT_FMT_RDLE_H

#include <stdint.h>

static inline uint16_t arc_rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}
static inline int16_t arc_rd_i16(const uint8_t *p) { return (int16_t)arc_rd_u16(p); }

static inline uint32_t arc_rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline int32_t arc_rd_i32(const uint8_t *p) { return (int32_t)arc_rd_u32(p); }

static inline uint64_t arc_rd_u64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) { v = v << 8 | p[i]; }
    return v;
}
static inline int64_t arc_rd_i64(const uint8_t *p) { return (int64_t)arc_rd_u64(p); }

#endif /* ARCPORT_FMT_RDLE_H */
