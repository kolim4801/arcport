/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-012 integer resampler tests (synthetic PCM, no game data): passthrough,
 * 2x up/down, interpolation values and a cross-arch determinism checksum. */
#include <stdio.h>
#include "core/resample.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Source over parallel L/R arrays. */
typedef struct { const int16_t *l, *r; int n, pos; } ramp_src;
static int ramp_get(void *u, int16_t *lr)
{
    ramp_src *s = (ramp_src *)u;
    if (s->pos >= s->n) return 0;
    lr[0] = s->l[s->pos];
    lr[1] = s->r[s->pos];
    s->pos++;
    return 1;
}

static void test_passthrough(void)
{
    static const int16_t L[] = { 0, 100, 200, -300, 400 };
    static const int16_t R[] = { 1, 101, 201, -299, 401 };
    ramp_src src = { L, R, 5, 0 };
    arc_resampler rs;
    arc_resample_init(&rs, ramp_get, &src, 44100, 44100);

    int16_t out[64];
    int got = arc_resample_read(&rs, out, 32);
    EXPECT(got == 5);                 /* in_rate==out_rate: exact count */
    for (int i = 0; i < 5; i++) {
        EXPECT(out[i * 2] == L[i]);
        EXPECT(out[i * 2 + 1] == R[i]);
    }
    EXPECT(arc_resample_ended(&rs));
    EXPECT(arc_resample_read(&rs, out, 32) == 0); /* drained */
}

static void test_upsample_2x(void)
{
    /* Multiples of 2 so midpoints are exact integers. */
    static const int16_t L[] = { 0, 100, 200 };
    static const int16_t R[] = { 0, 200, 400 };
    ramp_src src = { L, R, 3, 0 };
    arc_resampler rs;
    arc_resample_init(&rs, ramp_get, &src, 22050, 44100); /* step 0.5 */

    int16_t out[64];
    int got = arc_resample_read(&rs, out, 32);
    EXPECT(got >= 5);                 /* ~2x (plus a held final sample) */
    EXPECT(out[0] == 0   && out[1] == 0);     /* f0 */
    EXPECT(out[2] == 50  && out[3] == 100);   /* (f0+f1)/2 */
    EXPECT(out[4] == 100 && out[5] == 200);   /* f1 */
    EXPECT(out[6] == 150 && out[7] == 300);   /* (f1+f2)/2 */
    EXPECT(out[8] == 200 && out[9] == 400);   /* f2 */
}

static void test_downsample_2x(void)
{
    static const int16_t L[] = { 0, 100, 200, 300, 400 };
    static const int16_t R[] = { 0, 10,  20,  30,  40 };
    ramp_src src = { L, R, 5, 0 };
    arc_resampler rs;
    arc_resample_init(&rs, ramp_get, &src, 44100, 22050); /* step 2.0 */

    int16_t out[64];
    int got = arc_resample_read(&rs, out, 32);
    EXPECT(got == 3);                 /* every other frame: f0,f2,f4 */
    EXPECT(out[0] == 0   && out[1] == 0);
    EXPECT(out[2] == 200 && out[3] == 20);
    EXPECT(out[4] == 400 && out[5] == 40);
}

/* FNV-1a over the produced bytes: a cross-arch determinism signature. */
static uint32_t fnv1a(const int16_t *p, int samples)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < samples; i++) {
        uint16_t u = (uint16_t)p[i];
        h = (h ^ (u & 0xff)) * 16777619u;
        h = (h ^ (u >> 8)) * 16777619u;
    }
    return h;
}

static void test_determinism(void)
{
    static int16_t L[256], R[256];
    for (int i = 0; i < 256; i++) { L[i] = (int16_t)(i * 131 - 10000); R[i] = (int16_t)(20000 - i * 157); }
    ramp_src src = { L, R, 256, 0 };
    arc_resampler rs;
    arc_resample_init(&rs, ramp_get, &src, 44100, 32000); /* arbitrary ratio */

    static int16_t out[1024];
    int total = 0;
    for (;;) {
        int got = arc_resample_read(&rs, out + total * 2, 16);
        if (got == 0) break;
        total += got;
        if (total > 480) break;
    }
    uint32_t h = fnv1a(out, total * 2);
    printf("resample determinism: frames=%d fnv1a=0x%08x\n", total, h);
    EXPECT(h == 0x0aaedac4u);         /* golden: integer resample is bit-identical across arches */
}

static void test_fullscale_swing(void)
{
    /* -32768 -> 32767 swing at 3:4 ratio: diff*frac exceeds int32 unless the
     * interpolation widens (UB before the fix); every output must stay on the
     * segment between the two source samples. */
    static const int16_t L[] = { -32768, 32767, -32768, 32767 };
    static const int16_t R[] = { 32767, -32768, 32767, -32768 };
    ramp_src src = { L, R, 4, 0 };
    arc_resampler rs;
    arc_resample_init(&rs, ramp_get, &src, 33075, 44100); /* step 0.75 */

    int16_t out[64];
    int got = arc_resample_read(&rs, out, 32);
    EXPECT(got >= 4);
    EXPECT(out[0] == -32768 && out[1] == 32767);
    /* frame 1 at phase 0.75 between L -32768 and 32767: -32768 + 65535*0.75 */
    EXPECT(out[2] == (int16_t)(-32768 + ((65535LL * 0xC000) >> 16)));
    EXPECT(out[3] == (int16_t)(32767 + ((-65535LL * 0xC000) >> 16)));
}

int main(void)
{
    test_passthrough();
    test_upsample_2x();
    test_downsample_2x();
    test_determinism();
    test_fullscale_swing();
    if (fails) { printf("resample: %d FAILED\n", fails); return 1; }
    printf("resample: OK\n");
    return 0;
}
