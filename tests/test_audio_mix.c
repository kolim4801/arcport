/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-012 integer mixer tests (synthetic PCM, no game data): passthrough, voice
 * summing, clipping, per-voice volume, voice end, and a determinism checksum. */
#include <stdio.h>
#include "core/audio_mix.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Emits a constant (vl,vr) for `n` frames, then ends. */
typedef struct { int16_t vl, vr; int n, pos; } const_src;
static int const_get(void *u, int16_t *out, int frames)
{
    const_src *s = (const_src *)u;
    int i = 0;
    for (; i < frames && s->pos < s->n; i++, s->pos++) {
        out[i * 2] = s->vl;
        out[i * 2 + 1] = s->vr;
    }
    return i;
}

static void test_single_unity(void)
{
    const_src a = { 1000, -2000, 100, 0 };
    arc_mixer m;
    arc_mixer_init(&m, 44100);
    EXPECT(arc_mixer_add(&m, const_get, &a, ARC_MIX_UNITY_VOLUME) == 0);

    int16_t out[8];
    arc_mixer_mix(&m, out, 4);
    for (int i = 0; i < 4; i++) {
        EXPECT(out[i * 2] == 1000);
        EXPECT(out[i * 2 + 1] == -2000);
    }
    EXPECT(arc_mixer_active(&m));
}

static void test_sum_and_clip(void)
{
    /* Sum without clipping. */
    const_src a = { 10000, -5000, 100, 0 };
    const_src b = { 15000, -5000, 100, 0 };
    arc_mixer m;
    arc_mixer_init(&m, 44100);
    arc_mixer_add(&m, const_get, &a, ARC_MIX_UNITY_VOLUME);
    arc_mixer_add(&m, const_get, &b, ARC_MIX_UNITY_VOLUME);
    int16_t out[4];
    arc_mixer_mix(&m, out, 2);
    EXPECT(out[0] == 25000);
    EXPECT(out[1] == -10000);

    /* Sum with clipping at both rails. */
    const_src c = { 30000, -30000, 100, 0 };
    const_src d = { 30000, -30000, 100, 0 };
    arc_mixer_init(&m, 44100);
    arc_mixer_add(&m, const_get, &c, ARC_MIX_UNITY_VOLUME);
    arc_mixer_add(&m, const_get, &d, ARC_MIX_UNITY_VOLUME);
    arc_mixer_mix(&m, out, 2);
    EXPECT(out[0] == 32767);   /* +60000 clipped */
    EXPECT(out[1] == -32768);  /* -60000 clipped */
}

static void test_volume(void)
{
    const_src a = { 10000, 8000, 100, 0 };
    arc_mixer m;
    arc_mixer_init(&m, 44100);
    arc_mixer_add(&m, const_get, &a, ARC_MIX_UNITY_VOLUME / 2); /* Q8.8 half */
    int16_t out[2];
    arc_mixer_mix(&m, out, 1);
    EXPECT(out[0] == 5000);   /* 10000 * 128 >> 8 */
    EXPECT(out[1] == 4000);
}

static void test_voice_end(void)
{
    const_src a = { 7000, 7000, 2, 0 }; /* only 2 frames */
    arc_mixer m;
    arc_mixer_init(&m, 44100);
    arc_mixer_add(&m, const_get, &a, ARC_MIX_UNITY_VOLUME);
    int16_t out[8];
    arc_mixer_mix(&m, out, 4);
    EXPECT(out[0] == 7000 && out[2] == 7000);   /* first two frames */
    EXPECT(out[4] == 0 && out[6] == 0);         /* silence after end */
    EXPECT(!arc_mixer_active(&m));               /* voice deactivated */

    /* Silence when nothing is active. */
    arc_mixer_mix(&m, out, 2);
    EXPECT(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0);
}

static void test_fade(void)
{
    const_src a = { 8192, 4096, 512, 0 };
    arc_mixer m;
    arc_mixer_init(&m, 44100);
    int idx = arc_mixer_add(&m, const_get, &a, 0);
    EXPECT(idx == 0);
    if (idx < 0) return;
    arc_voice *vo = &m.voices[idx];
    int16_t out[202];

    arc_mixer_fade_voice(&m, idx, ARC_MIX_UNITY_VOLUME, 100, 0);
    arc_mixer_mix(&m, out, 50);
    EXPECT(vo->fade_pos == 50 && vo->volume == ARC_MIX_UNITY_VOLUME / 2);
    arc_mixer_mix(&m, out + 100, 51);
    EXPECT(out[0] == 0 && out[1] == 0);
    for (int f = 1; f <= 100; f++) {
        EXPECT(out[2 * f] > out[2 * (f - 1)]);
        EXPECT(out[2 * f + 1] > out[2 * (f - 1) + 1]);
    }
    EXPECT(out[200] == a.vl && out[201] == a.vr);
    EXPECT(vo->volume == ARC_MIX_UNITY_VOLUME);
    EXPECT(vo->fade_frames == 0 && vo->active == 1);
    arc_mixer_mix(&m, out, 1);
    EXPECT(out[0] == a.vl && out[1] == a.vr);

    arc_mixer_fade_voice(&m, idx, 0, 100, 1);
    arc_mixer_mix(&m, out, 99);
    EXPECT(vo->active == 1 && vo->fade_pos == 99);
    arc_mixer_mix(&m, out + 198, 2);
    EXPECT(out[0] == a.vl && out[1] == a.vr);
    for (int f = 1; f <= 100; f++) {
        EXPECT(out[2 * f] < out[2 * (f - 1)]);
        EXPECT(out[2 * f + 1] < out[2 * (f - 1) + 1]);
    }
    EXPECT(out[200] == 0 && out[201] == 0);
    EXPECT(vo->volume == 0 && vo->active == 0);
    EXPECT(vo->fade_frames == 0 && vo->fade_pos == 0 && vo->fade_stop_at_end == 0);

    EXPECT(arc_mixer_add(&m, const_get, &a, 0) == idx);
    arc_mixer_fade_voice(&m, idx, ARC_MIX_UNITY_VOLUME, 100, 1);
    arc_mixer_fade_voice(&m, idx, ARC_MIX_UNITY_VOLUME, 0, 0);
    EXPECT(vo->volume == ARC_MIX_UNITY_VOLUME && vo->active == 1);
    EXPECT(vo->fade_frames == 0 && vo->fade_pos == 0 && vo->fade_stop_at_end == 0);
    arc_mixer_mix(&m, out, 1);
    EXPECT(out[0] == a.vl && out[1] == a.vr);

    arc_mixer_fade_voice(&m, idx, 0, 2, 1);
    arc_mixer_mix(&m, out, 1);
    EXPECT(vo->fade_pos == 1 && vo->fade_stop_at_end == 1);
    arc_mixer_set_volume(&m, idx, ARC_MIX_UNITY_VOLUME / 2);
    EXPECT(vo->fade_frames == 0 && vo->fade_pos == 0 && vo->fade_stop_at_end == 0);
    arc_mixer_mix(&m, out, 2);
    EXPECT(out[0] == a.vl / 2 && out[1] == a.vr / 2);
    EXPECT(out[2] == a.vl / 2 && out[3] == a.vr / 2 && vo->active == 1);

    arc_mixer_fade_voice(&m, idx, -1, 0, 1);
    EXPECT(vo->volume == 0 && vo->active == 0);

    a.pos = 0;
    EXPECT(arc_mixer_add(&m, const_get, &a, ARC_MIX_UNITY_VOLUME) == idx);
    arc_mixer_fade_voice(&m, idx, ARC_MIX_UNITY_VOLUME / 2, 5, 1);
    arc_mixer_mix(&m, out, 16);
    for (int f = 0; f < 5; f++)
        EXPECT(out[2 * f] != 0 && out[2 * f + 1] != 0);
    for (int f = 5; f < 16; f++)
        EXPECT(out[2 * f] == 0 && out[2 * f + 1] == 0);
    EXPECT(a.pos == 5 && !vo->active);
}

/* FNV-1a signature of the mixed bytes. */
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

/* Ramp source: deterministic integer waveform. */
typedef struct { int32_t phase, inc; int16_t amp; int n, pos; } ramp_src;
static int ramp_get(void *u, int16_t *out, int frames)
{
    ramp_src *s = (ramp_src *)u;
    int i = 0;
    for (; i < frames && s->pos < s->n; i++, s->pos++) {
        /* triangle-ish deterministic value, integer only */
        int32_t t = (s->phase + s->pos * s->inc) & 0x3ff;
        int16_t v = (int16_t)((t - 512) * s->amp / 512);
        out[i * 2] = v;
        out[i * 2 + 1] = (int16_t)(-v);
    }
    return i;
}

static void test_determinism(void)
{
    ramp_src a = { 0, 7, 12000, 500, 0 };
    ramp_src b = { 123, 13, 9000, 500, 0 };
    ramp_src c = { 777, 29, 6000, 300, 0 };
    arc_mixer m;
    arc_mixer_init(&m, 44100);
    arc_mixer_add(&m, ramp_get, &a, ARC_MIX_UNITY_VOLUME);
    arc_mixer_add(&m, ramp_get, &b, ARC_MIX_UNITY_VOLUME * 3 / 4);
    arc_mixer_add(&m, ramp_get, &c, ARC_MIX_UNITY_VOLUME / 2);

    static int16_t out[600 * 2];
    int done = 0;
    while (arc_mixer_active(&m) && done < 500) {
        arc_mixer_mix(&m, out + done * 2, 64);
        done += 64;
    }
    uint32_t h = fnv1a(out, done * 2);
    printf("mixer determinism: frames=%d fnv1a=0x%08x\n", done, h);
    EXPECT(h == 0xccbd7247u);   /* golden: integer mix is bit-identical across arches */
}

int main(void)
{
    test_single_unity();
    test_sum_and_clip();
    test_volume();
    test_voice_end();
    test_fade();
    test_determinism();
    if (fails) { printf("audio_mix: %d FAILED\n", fails); return 1; }
    printf("audio_mix: OK\n");
    return 0;
}
