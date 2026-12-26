/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room unit & fuzz tests for src/fmt/bik.{h,c} (D-141 / B-035). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/bik.h"
#include "fmt/fmt.h"

static int fails;
#define EXPECT(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

typedef struct {
    uint8_t *b;
    size_t   n;
    size_t   cap;
} buf_t;

static void bput(buf_t *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) {
        x->cap = (x->n + n) * 2u + 256u;
        x->b = realloc(x->b, x->cap);
    }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}

static void bu16(buf_t *x, uint16_t v)
{
    uint8_t t[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    bput(x, t, 2);
}

static void bu32(buf_t *x, uint32_t v)
{
    uint8_t t[4] = {
        (uint8_t)v,
        (uint8_t)(v >> 8),
        (uint8_t)(v >> 16),
        (uint8_t)(v >> 24),
    };
    bput(x, t, 4);
}

static void write_u32_at(buf_t *x, size_t off, uint32_t v)
{
    x->b[off + 0] = (uint8_t)v;
    x->b[off + 1] = (uint8_t)(v >> 8);
    x->b[off + 2] = (uint8_t)(v >> 16);
    x->b[off + 3] = (uint8_t)(v >> 24);
}

static buf_t build_biki_2frames_2audio(char rev)
{
    buf_t f = {0};
    const char magic[4] = { 'B', 'I', 'K', rev };
    bput(&f, magic, 4);
    bu32(&f, 0u);     /* 0x04 file_size_minus_8 (patched at end) */
    bu32(&f, 2u);     /* 0x08 frame_count */
    bu32(&f, 64u);    /* 0x0C max_frame_size */
    bu32(&f, 2u);     /* 0x10 internal_frames */
    bu32(&f, 320u);   /* 0x14 width */
    bu32(&f, 200u);   /* 0x18 height */
    bu32(&f, 24u);    /* 0x1C fps_num */
    bu32(&f, 1u);     /* 0x20 fps_den */
    bu32(&f, 0x00u);  /* 0x24 video_flags */
    bu32(&f, 2u);     /* 0x28 audio_track_count */

    /* Audio track descriptors (3 arrays * 2 tracks * 4 bytes = 24 bytes). */
    bu32(&f, 1024u);  /* track 0 max_in_size */
    bu32(&f, 2048u);  /* track 1 max_in_size */
    bu16(&f, 22050u); bu16(&f, 0x1000u); /* track 0: mono FFT */
    bu16(&f, 44100u); bu16(&f, 0x2000u); /* track 1: stereo DCT */
    bu32(&f, 10u);    /* track 0 id */
    bu32(&f, 20u);    /* track 1 id */

    size_t table_off = f.n;
    bu32(&f, 0u);     /* frame 0 offset (patched) */
    bu32(&f, 0u);     /* frame 1 offset (patched) */
    bu32(&f, 0u);     /* frame 2 end offset (patched) */

    /* Frame 0 (keyframe): audio track 0 (4 bytes payload), track 1 (0 bytes), ARCB video */
    uint32_t f0_off = (uint32_t)f.n;
    bu32(&f, 4u);
    bput(&f, "AUD0", 4);
    bu32(&f, 0u);
    bput(&f, "ARCB", 4);
    bu32(&f, 0xFF112233u);
    bu32(&f, 0xFFCCDDEEu);

    /* Frame 1 (non-keyframe): audio track 0 (0 bytes), track 1 (6 bytes), raw preview bytes */
    uint32_t f1_off = (uint32_t)f.n;
    bu32(&f, 0u);
    bu32(&f, 6u);
    bput(&f, "AUD1XY", 6);
    bput(&f, "BINKRAWVIDEO", 12);

    uint32_t f2_off = (uint32_t)f.n;

    write_u32_at(&f, 4u, (uint32_t)(f.n - 8u));
    write_u32_at(&f, table_off + 0u, f0_off | 1u); /* keyframe bit 0 set */
    write_u32_at(&f, table_off + 4u, f1_off);      /* delta frame */
    write_u32_at(&f, table_off + 8u, f2_off);
    return f;
}

static void t_valid_biki_and_variants(void)
{
    const char revs[4] = { 'f', 'g', 'h', 'i' };
    for (int r = 0; r < 4; r++) {
        buf_t f = build_biki_2frames_2audio(revs[r]);
        arc_bik *bik = NULL;
        EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
        EXPECT(bik != NULL);

        arc_bik_info info;
        EXPECT(arc_bik_get_info(bik, &info) == ARC_FMT_OK);
        EXPECT(info.revision == (uint8_t)revs[r]);
        EXPECT(info.fourcc[0] == 'B' && info.fourcc[3] == revs[r]);
        EXPECT(info.frame_count == 2u);
        EXPECT(info.width == 320u && info.height == 200u);
        EXPECT(info.fps_num == 24u && info.fps_den == 1u);
        EXPECT(info.audio_track_count == 2u);

        uint32_t dur_ms = 0u;
        EXPECT(arc_bik_frame_duration_ms(bik, &dur_ms) == ARC_FMT_OK);
        EXPECT(dur_ms == 42u); /* round(1000 / 24) = 42 */

        arc_bik_audio_track_info t0, t1;
        EXPECT(arc_bik_audio_track(bik, 0u, &t0) == ARC_FMT_OK);
        EXPECT(arc_bik_audio_track(bik, 1u, &t1) == ARC_FMT_OK);
        EXPECT(arc_bik_audio_track(bik, 2u, &t1) == ARC_FMT_ERANGE);
        EXPECT(t0.sample_rate == 22050u && t0.channels == 1u && t0.track_id == 10u);
        EXPECT(t1.sample_rate == 44100u && t1.channels == 2u && t1.track_id == 20u);

        EXPECT(arc_bik_frame_is_keyframe(bik, 0u) == 1);
        EXPECT(arc_bik_frame_is_keyframe(bik, 1u) == 0);

        arc_bik_frame_view v0, v1;
        EXPECT(arc_bik_demux_frame(bik, 0u, &v0) == ARC_FMT_OK);
        EXPECT(v0.is_keyframe == 1);
        EXPECT(v0.audio_packet_count == 2u);
        EXPECT(v0.video_len == 12u);
        EXPECT(memcmp(v0.video_data, "ARCB", 4) == 0);

        const uint8_t *pkt = NULL;
        size_t pkt_len = 99u;
        EXPECT(arc_bik_frame_audio_packet(bik, 0u, 0u, &pkt, &pkt_len) == ARC_FMT_OK);
        EXPECT(pkt_len == 4u && memcmp(pkt, "AUD0", 4) == 0);
        EXPECT(arc_bik_frame_audio_packet(bik, 0u, 1u, &pkt, &pkt_len) == ARC_FMT_OK);
        EXPECT(pkt == NULL && pkt_len == 0u);

        EXPECT(arc_bik_demux_frame(bik, 1u, &v1) == ARC_FMT_OK);
        EXPECT(v1.is_keyframe == 0);
        EXPECT(v1.video_len == 12u);
        EXPECT(arc_bik_frame_audio_packet(bik, 1u, 1u, &pkt, &pkt_len) == ARC_FMT_OK);
        EXPECT(pkt_len == 6u && memcmp(pkt, "AUD1XY", 6) == 0);

        /* Render both frames into 400x300 ARGB (320x200 scales to 400x250 centered at y=25). */
        uint32_t *fb0 = malloc(400u * 300u * sizeof(uint32_t));
        uint32_t *fb1 = malloc(400u * 300u * sizeof(uint32_t));
        EXPECT(arc_bik_render_frame_argb(bik, 0u, fb0, 400, 300, 400) == ARC_FMT_OK);
        EXPECT(arc_bik_render_frame_argb(bik, 1u, fb1, 400, 300, 400) == ARC_FMT_OK);
        /* Top/bottom letterbox bars must be opaque black. */
        EXPECT(fb0[0] == 0xFF000000u);
        EXPECT(fb0[299 * 400 + 200] == 0xFF000000u);
        /* ARCB interior pixel uses base_argb = 0xFF112233. */
        EXPECT(fb0[100 * 400 + 200] == 0xFF112233u);
        /* Non-ARCB frame 1 produces distinct dark-bronze preview pixels. */
        EXPECT(fb1[0] == 0xFF000000u);
        EXPECT(fb1[100 * 400 + 200] != 0xFF000000u);
        EXPECT(fb1[100 * 400 + 200] != fb0[100 * 400 + 200]);

        free(fb0);
        free(fb1);
        arc_bik_free(bik);
        free(f.b);
    }
}

static void t_error_cases(void)
{
    arc_bik *bik = NULL;
    EXPECT(arc_bik_open(NULL, 64u, &bik) == ARC_FMT_EINVAL);

    /* Bad magic */
    const uint8_t bad_magic[44] = { 'S', 'M', 'K', '2' };
    EXPECT(arc_bik_open(bad_magic, sizeof bad_magic, &bik) == ARC_FMT_EMAGIC);
    EXPECT(bik == NULL);

    /* Truncated header */
    buf_t base = build_biki_2frames_2audio('i');
    EXPECT(arc_bik_open(base.b, 3u, &bik) == ARC_FMT_ETRUNC);
    EXPECT(arc_bik_open(base.b, 20u, &bik) == ARC_FMT_ETRUNC);

    /* Range errors: frame_count == 0, width > 4096, fps_den == 0, audio_track_count > 256 */
    buf_t f = build_biki_2frames_2audio('i');
    write_u32_at(&f, 8u, 0u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_ERANGE);
    free(f.b);

    f = build_biki_2frames_2audio('i');
    write_u32_at(&f, 20u, 8192u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_ERANGE);
    free(f.b);

    f = build_biki_2frames_2audio('i');
    write_u32_at(&f, 32u, 0u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_ERANGE);
    free(f.b);

    f = build_biki_2frames_2audio('i');
    write_u32_at(&f, 40u, 257u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_ERANGE);
    free(f.b);

    /* Non-monotonic frame table: swap frame 0 and frame 1 offsets */
    f = build_biki_2frames_2audio('i');
    size_t tbl = 44u + 2u * 12u;
    uint32_t o0 = (uint32_t)(f.b[tbl] | (f.b[tbl + 1] << 8) |
                             (f.b[tbl + 2] << 16) | (f.b[tbl + 3] << 24));
    uint32_t o1 = (uint32_t)(f.b[tbl + 4] | (f.b[tbl + 5] << 8) |
                             (f.b[tbl + 6] << 16) | (f.b[tbl + 7] << 24));
    write_u32_at(&f, tbl + 0u, o1 | 1u);
    write_u32_at(&f, tbl + 4u, o0 & ~1u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_ERANGE);
    free(f.b);

    /* Truncated frame table / file shorter than declared size or last offset */
    f = build_biki_2frames_2audio('i');
    EXPECT(arc_bik_open(f.b, tbl + 6u, &bik) == ARC_FMT_ETRUNC);
    EXPECT(arc_bik_open(f.b, f.n - 2u, &bik) == ARC_FMT_ETRUNC);
    free(f.b);
    free(base.b);
}

static uint32_t xorshift32(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static void t_fuzz_5000(void)
{
    buf_t seed = build_biki_2frames_2audio('i');
    uint32_t prng = 0x13572468u;
    uint8_t scratch[256];
    uint32_t render_buf[64 * 64];

    for (int iter = 0; iter < 5000; iter++) {
        size_t len;
        if ((iter & 1) == 0) {
            /* Mutate copy of valid BIKi container. */
            len = (size_t)(xorshift32(&prng) % (uint32_t)(seed.n + 1u));
            if (len > sizeof scratch) { len = sizeof scratch; }
            memcpy(scratch, seed.b, len);
            if (len > 0u) {
                uint32_t flips = 1u + (xorshift32(&prng) % 4u);
                for (uint32_t k = 0u; k < flips; k++) {
                    size_t idx = (size_t)(xorshift32(&prng) % (uint32_t)len);
                    scratch[idx] ^= (uint8_t)(xorshift32(&prng) & 0xFFu);
                }
            }
        } else {
            /* Pure random bytes with occasional forced BIK magic. */
            len = (size_t)(xorshift32(&prng) % sizeof scratch);
            for (size_t j = 0u; j < len; j++) {
                scratch[j] = (uint8_t)(xorshift32(&prng) & 0xFFu);
            }
            if (len >= 4u && (iter % 4 == 1)) {
                scratch[0] = 'B'; scratch[1] = 'I'; scratch[2] = 'K';
                scratch[3] = (uint8_t)('f' + (xorshift32(&prng) % 4u));
            }
        }

        arc_bik *bik = NULL;
        int rc = arc_bik_open(scratch, len, &bik);
        if (rc == ARC_FMT_OK) {
            EXPECT(bik != NULL);
            arc_bik_frame_view view;
            (void)arc_bik_demux_frame(bik, 0u, &view);
            (void)arc_bik_render_frame_argb(bik, 0u, render_buf, 64, 64, 64);
            arc_bik_free(bik);
        } else {
            EXPECT(bik == NULL);
            EXPECT(rc < 0);
        }
    }
    free(seed.b);
}

/* ===================== ARC-16: container hardening ===================== */

static buf_t build_biki_0audio(void)
{
    buf_t f = {0};
    const char magic[4] = { 'B', 'I', 'K', 'i' };
    bput(&f, magic, 4);
    bu32(&f, 0u);     /* file size (patched) */
    bu32(&f, 4u);     /* frame_count */
    bu32(&f, 64u);
    bu32(&f, 4u);
    bu32(&f, 320u);
    bu32(&f, 200u);
    bu32(&f, 24u);
    bu32(&f, 1u);
    bu32(&f, 0u);
    bu32(&f, 0u);     /* audio tracks */

    size_t table_off = f.n;
    for (int i = 0; i < 5; i++) { bu32(&f, 0u); }

    uint32_t f0 = (uint32_t)f.n;
    bput(&f, "ARCB", 4);
    bu32(&f, 0xFF112233u);
    bu32(&f, 0xFFCCDDEEu);
    uint32_t f1 = (uint32_t)f.n;
    bput(&f, "V2", 2); /* frame 1 is empty; frame 2 starts at the same offset */

    write_u32_at(&f, 4u, (uint32_t)(f.n - 8u));
    write_u32_at(&f, table_off + 0u, f0 | 1u);
    write_u32_at(&f, table_off + 4u, f1);      /* zero-length middle frame */
    write_u32_at(&f, table_off + 8u, f1);
    write_u32_at(&f, table_off + 12u, f1 + 2u);
    write_u32_at(&f, table_off + 16u, f1 + 2u); /* zero-length last frame */
    return f;
}

static void t_arc16_container_hardening(void)
{
    arc_bik *bik = NULL;

    /* Implausible largest-frame hint (> 1e9) must be rejected. */
    buf_t f = build_biki_2frames_2audio('i');
    write_u32_at(&f, 12u, 2000000000u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_ERANGE);
    free(f.b);

    /* largest frame 0 == advisory unknown: accepted, actual span recomputed. */
    f = build_biki_2frames_2audio('i');
    write_u32_at(&f, 12u, 0u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        arc_bik_info inf;
        EXPECT(arc_bik_get_info(bik, &inf) == ARC_FMT_OK);
        EXPECT(inf.max_frame_size == 0u);
        EXPECT(inf.max_frame_size_actual > 0u);
        EXPECT(inf.max_frame_size_actual <= f.n);
    }
    arc_bik_free(bik);
    free(f.b);

    /* Zero sample rate cannot drive an audio clock. Track 0 rate lives at
     * 44 + 2*4 (max_in_size array). */
    f = build_biki_2frames_2audio('i');
    write_u32_at(&f, 52u, 0u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_ERANGE);
    free(f.b);

    /* A frame start equal to EOF with a matching end offset is the legal
     * empty trailing frame at container level (zero span, no OOB access);
     * demuxing it with audio tracks is a defined ETRUNC because the audio
     * length prefixes cannot fit in a zero-byte frame. */
    f = build_biki_2frames_2audio('i');
    {
        size_t tbl = 44u + 2u * 12u;
        arc_bik_frame_view v1;
        write_u32_at(&f, tbl + 4u, (uint32_t)f.n);
        EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
        EXPECT(arc_bik_demux_frame(bik, 1u, &v1) == ARC_FMT_ETRUNC);
        arc_bik_free(bik);
    }
    free(f.b);

    /* Zero-length video-only frames are legal (length = offset delta),
     * including an empty trailing frame whose start equals EOF. */
    f = build_biki_0audio();
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        arc_bik_info inf;
        arc_bik_frame_view v0, v1, v2, v3;
        EXPECT(arc_bik_get_info(bik, &inf) == ARC_FMT_OK);
        EXPECT(inf.audio_track_count == 0u);
        EXPECT(inf.frame_count == 4u);
        EXPECT(inf.max_frame_size_actual == 12u);
        EXPECT(arc_bik_demux_frame(bik, 0u, &v0) == ARC_FMT_OK);
        EXPECT(v0.video_len == 12u);
        EXPECT(arc_bik_demux_frame(bik, 1u, &v1) == ARC_FMT_OK);
        EXPECT(v1.video_len == 0u);
        EXPECT(arc_bik_demux_frame(bik, 2u, &v2) == ARC_FMT_OK);
        EXPECT(v2.video_len == 2u);
        EXPECT(v2.video_data[0] == 'V' && v2.video_data[1] == '2');
        EXPECT(arc_bik_demux_frame(bik, 3u, &v3) == ARC_FMT_OK);
        EXPECT(v3.video_len == 0u);
    }
    arc_bik_free(bik);
    free(f.b);
}

/* ================= ARC-16: documented Bink Audio subset ================= */

typedef struct {
    buf_t   b;
    uint32_t bit;
    uint8_t  cur;
} bitw_t;

static void bw_put(bitw_t *w, uint32_t v, uint32_t n)
{
    for (uint32_t k = 0u; k < n; k++) {
        uint32_t idx = w->bit & 7u;
        if (idx == 0u) { w->cur = 0u; }
        w->cur = (uint8_t)(w->cur |
                           (uint8_t)((((v >> k) & 1u) << idx)));
        w->bit++;
        if ((w->bit & 7u) == 0u) {
            bput(&w->b, &w->cur, 1u);
            w->cur = 0u;
        }
    }
}

static void bw_flush(bitw_t *w)
{
    if ((w->bit & 7u) != 0u) {
        bput(&w->b, &w->cur, 1u);
    }
}

/* Synthetic encoder for the documented block header: per channel two
 * 29-bit packed floats (exp5|mant23|sign), then band_count quant indices. */
static void aud_encode_header(bitw_t *w, uint32_t channels,
                              uint32_t band_count)
{
    for (uint32_t ch = 0u; ch < channels; ch++) {
        for (uint32_t c = 0u; c < 2u; c++) {
            uint32_t ex = (ch == 0u && c == 0u) ? 31u
                        : (ch == 1u ? 12u : 0u);
            uint32_t ma = (ch == 0u && c == 0u) ? 0x7FFFFFu
                        : (ch == 1u ? 0x123456u : 0u);
            uint32_t sg = (ch == 0u && c == 0u) ? 1u : 0u;
            bw_put(w, ex, 5u);
            bw_put(w, ma, 23u);
            bw_put(w, sg, 1u);
        }
    }
    for (uint32_t i = 0u; i < band_count; i++) {
        bw_put(w, i * 10u, 8u); /* 0,10,...: >= 95 exercises the cap */
    }
}

static buf_t build_biki_3frames_1audio(uint16_t rate, uint16_t flags,
                                       const uint8_t *aud, size_t aud_len)
{
    buf_t f = {0};
    const char magic[4] = { 'B', 'I', 'K', 'i' };
    bput(&f, magic, 4);
    bu32(&f, 0u);
    bu32(&f, 3u);     /* frame_count */
    bu32(&f, 128u);
    bu32(&f, 3u);
    bu32(&f, 320u);
    bu32(&f, 200u);
    bu32(&f, 24u);    /* fps 24/1 */
    bu32(&f, 1u);
    bu32(&f, 0u);
    bu32(&f, 1u);     /* 1 audio track */
    bu32(&f, 1024u);                    /* max_in_size[0] */
    bu16(&f, rate);
    bu16(&f, flags);
    bu32(&f, 7u);                       /* track id */

    size_t table_off = f.n;
    for (int i = 0; i < 4; i++) { bu32(&f, 0u); } /* 3 frames + end */

    uint32_t f0 = (uint32_t)f.n;
    bu32(&f, (uint32_t)aud_len);
    bput(&f, aud, aud_len);
    bput(&f, "V0", 2);
    if ((f.n & 1u) != 0u) {
        const uint8_t pad = 0u; /* bit 0 of an offset is the keyframe flag:
                                 * keep frame starts even */
        bput(&f, &pad, 1u);
    }
    uint32_t f1 = (uint32_t)f.n;
    bu32(&f, 0u);
    bput(&f, "V1", 2);
    uint32_t f2 = (uint32_t)f.n;
    bu32(&f, 0u);
    bput(&f, "V2", 2);
    uint32_t f3 = (uint32_t)f.n;

    write_u32_at(&f, 4u, (uint32_t)(f.n - 8u));
    write_u32_at(&f, table_off + 0u, f0 | 1u);
    write_u32_at(&f, table_off + 4u, f1);
    write_u32_at(&f, table_off + 8u, f2);
    write_u32_at(&f, table_off + 12u, f3);
    return f;
}

static void t_arc16_audio_probe_and_fallback(void)
{
    arc_bik *bik = NULL;
    bitw_t w = { { 0, 0, 0 }, 0u, 0u };

    /* Mono FFT 22050 Hz: documented frame_len 4096, 23 quantizer bands. */
    aud_encode_header(&w, 1u, 23u);
    bw_flush(&w);
    buf_t f = build_biki_3frames_1audio(22050u, 0x0000u, w.b.b, w.b.n);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        arc_bik_audio_probe p;
        EXPECT(arc_bik_audio_probe_packet(bik, 0u, 0u, &p) ==
               ARC_FMT_OK);
        EXPECT(p.sample_rate == 22050u);
        EXPECT(p.channels == 1u);
        EXPECT(p.algorithm == 0u);
        EXPECT(p.frame_len == 4096u);
        EXPECT(p.band_count == 23u);
        EXPECT(p.band_edge[0] == 1u);
        EXPECT(p.band_edge[1] == 18u);   /* 100 * 2048 / 11025 */
        EXPECT(p.band_edge[p.band_count] == 2048u); /* frame_len / 2 */
        EXPECT(p.expected_samples == 919u); /* ceil(22050 / 24) */
        EXPECT(p.expected_blocks == 1u);
        EXPECT(p.blocks_parsed == 1u);
        EXPECT(p.coefficient_decode == 0u);
        EXPECT(p.lead_coef_raw[0][0] == 0x1FFFFFFFu);
        EXPECT(p.lead_coef_raw[0][1] == 0u);
        EXPECT(p.quant_idx[9] == 90u);
        EXPECT(p.quant_idx[10] == 95u);  /* 100 capped */
        EXPECT(p.quant_idx[22] == 95u);  /* 220 capped (last band) */

        /* Defined silence fallback with exact sample pacing. */
        static int16_t pcm[8192];
        size_t got = 0u;
        EXPECT(arc_bik_audio_decode_s16(bik, 0u, 0u, pcm, 8192u, &got) ==
               ARC_FMT_OK);
        EXPECT(got == 919u);
        int all_zero = 1;
        for (size_t i = 0u; i < got; i++) {
            if (pcm[i] != 0) { all_zero = 0; }
        }
        EXPECT(all_zero);

        /* Too-small caller buffer reports the exact wanted size. */
        size_t want = 0u;
        EXPECT(arc_bik_audio_decode_s16(bik, 0u, 0u, pcm, 100u, &want) ==
               ARC_FMT_ETRUNC);
        EXPECT(want == 919u);

        /* Empty packet (frame 1) is legal: silence, header not parsed. */
        EXPECT(arc_bik_audio_probe_packet(bik, 1u, 0u, &p) ==
               ARC_FMT_OK);
        EXPECT(p.blocks_parsed == 0u);
        EXPECT(p.expected_samples == 919u); /* ceil(44100/24) - ceil(22050/24) */
        EXPECT(arc_bik_audio_decode_s16(bik, 1u, 0u, pcm, 8192u, &got) ==
               ARC_FMT_OK);
        EXPECT(got == 919u);

        /* Out-of-range frames/tracks. */
        EXPECT(arc_bik_audio_probe_packet(bik, 3u, 0u, &p) ==
               ARC_FMT_ERANGE);
        EXPECT(arc_bik_audio_probe_packet(bik, 0u, 1u, &p) ==
               ARC_FMT_ERANGE);
    }
    arc_bik_free(bik);
    free(f.b);
    free(w.b.b);

    /* Stereo DCT 44100 Hz: frame_len 8192, 25 bands, 4 leading floats. */
    bitw_t w2 = { { 0, 0, 0 }, 0u, 0u };
    aud_encode_header(&w2, 2u, 25u);
    bw_flush(&w2);
    f = build_biki_3frames_1audio(44100u, 0x3000u, w2.b.b, w2.b.n);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        arc_bik_audio_probe p;
        EXPECT(arc_bik_audio_probe_packet(bik, 0u, 0u, &p) ==
               ARC_FMT_OK);
        EXPECT(p.channels == 2u);
        EXPECT(p.algorithm == 1u);
        EXPECT(p.frame_len == 8192u);
        EXPECT(p.band_count == 25u);
        EXPECT(p.expected_samples == 1838u); /* ceil(44100 / 24) */
        EXPECT(p.lead_coef_raw[1][0] == 0x0C2468ACu);

        static int16_t pcm[16384];
        size_t got = 0u;
        EXPECT(arc_bik_audio_decode_s16(bik, 0u, 0u, pcm, 16384u, &got) ==
               ARC_FMT_OK);
        EXPECT(got == 3676u); /* 1838 * 2 channels */
        EXPECT(pcm[0] == 0 && pcm[3675] == 0);
    }
    arc_bik_free(bik);
    free(f.b);
    free(w2.b.b);

    /* Malformed: packet truncated inside the quant array. */
    bitw_t w3 = { { 0, 0, 0 }, 0u, 0u };
    aud_encode_header(&w3, 1u, 23u);
    bw_flush(&w3);
    f = build_biki_3frames_1audio(22050u, 0x0000u, w3.b.b,
                                  w3.b.n > 3u ? w3.b.n - 3u : 0u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        arc_bik_audio_probe p;
        EXPECT(arc_bik_audio_probe_packet(bik, 0u, 0u, &p) ==
               ARC_FMT_ECODEC);
    }
    arc_bik_free(bik);
    free(f.b);
    free(w3.b.b);

    /* All 25 critical bands below half rate (50000 Hz): 26 quantizer bands
     * and the final frame_len/2 edge must still be present. */
    bitw_t w4 = { { 0, 0, 0 }, 0u, 0u };
    aud_encode_header(&w4, 1u, 26u);
    bw_flush(&w4);
    f = build_biki_3frames_1audio(50000u, 0x0000u, w4.b.b, w4.b.n);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        arc_bik_audio_probe p;
        EXPECT(arc_bik_audio_probe_packet(bik, 0u, 0u, &p) ==
               ARC_FMT_OK);
        EXPECT(p.frame_len == 8192u);
        EXPECT(p.band_count == 26u);
        EXPECT(p.band_edge[0] == 1u);
        EXPECT(p.band_edge[26] == 4096u);
        EXPECT(p.expected_samples == 2084u); /* ceil(50000 / 24) */
        EXPECT(p.band_edge[p.band_count] == p.frame_len / 2u);
    }
    arc_bik_free(bik);
    free(f.b);
    free(w4.b.b);

    /* Absurd frame duration must not wrap the per-frame sample count. */
    bitw_t w5 = { { 0, 0, 0 }, 0u, 0u };
    aud_encode_header(&w5, 1u, 23u);
    bw_flush(&w5);
    f = build_biki_3frames_1audio(22050u, 0x0000u, w5.b.b, w5.b.n);
    write_u32_at(&f, 28u, 1u);        /* fps_num = 1 */
    write_u32_at(&f, 32u, 200000u);   /* fps_den = 200000 */
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        arc_bik_audio_probe p;
        EXPECT(arc_bik_audio_probe_packet(bik, 0u, 0u, &p) ==
               ARC_FMT_ERANGE);
    }
    arc_bik_free(bik);
    free(f.b);
    free(w5.b.b);

    EXPECT(arc_bik_audio_probe_packet(NULL, 0u, 0u, NULL) ==
           ARC_FMT_EINVAL);
}

/* ================= ARC-16: integer overflow fail-closed pins ================= */

static buf_t build_biki_many_empty(uint32_t frame_count, uint32_t fps_num,
                                   uint32_t fps_den, uint16_t rate)
{
    buf_t f = {0};
    const char magic[4] = { 'B', 'I', 'K', 'i' };
    bput(&f, magic, 4);
    bu32(&f, 0u);            /* file size (patched) */
    bu32(&f, frame_count);
    bu32(&f, 8u);            /* largest frame hint */
    bu32(&f, frame_count);
    bu32(&f, 320u);
    bu32(&f, 200u);
    bu32(&f, fps_num);
    bu32(&f, fps_den);
    bu32(&f, 0u);
    bu32(&f, 1u);            /* one audio track */
    bu32(&f, 64u);
    bu16(&f, rate);
    bu16(&f, 0u);
    bu32(&f, 1u);

    size_t table_off = f.n;
    for (uint32_t i = 0u; i <= frame_count; i++) { bu32(&f, 0u); }

    /* Each frame: 4-byte zero audio packet length + 1-byte video payload +
     * 1 pad byte (6 bytes: frame starts stay even because bit 0 of an
     * offset is the keyframe flag). */
    uint32_t dstart = (uint32_t)f.n;
    for (uint32_t i = 0u; i < frame_count; i++) {
        bu32(&f, 0u);
        bput(&f, "X", 1);
        bput(&f, "\0", 1);
    }

    write_u32_at(&f, 4u, (uint32_t)(f.n - 8u));
    for (uint32_t i = 0u; i < frame_count; i++) {
        write_u32_at(&f, table_off + (size_t)i * 4u,
                     dstart + (uint32_t)i * 6u);
    }
    write_u32_at(&f, table_off + (size_t)frame_count * 4u,
                 dstart + frame_count * 6u);
    return f;
}

static void t_arc16_overflow_pins(void)
{
    arc_bik *bik = NULL;

    /* rate * fps_den * frames overflows uint64: sample clock fails closed. */
    buf_t f = build_biki_many_empty(100000u, 1u, 4000000000u, 65535u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    EXPECT(arc_bik_audio_samples_at_frame(bik, 0u, 100000u) == 0u);
    {
        arc_bik_audio_probe p;
        EXPECT(arc_bik_audio_probe_packet(bik, 0u, 0u, &p) ==
               ARC_FMT_ERANGE);
    }
    arc_bik_free(bik);
    free(f.b);

    /* Huge fps_den: pts/duration saturate instead of wrapping, done stays
     * honest. */
    f = build_biki_many_empty(23u, 1u, 5000000u, 20000u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    EXPECT(arc_bik_frame_pts_ms(bik, 22u) == 0xFFFFFFFFu);
    {
        uint32_t dur = 0u;
        EXPECT(arc_bik_frame_duration_ms(bik, &dur) == ARC_FMT_OK);
        EXPECT(dur == 0xFFFFFFFFu);
        arc_bik_avsync a;
        EXPECT(arc_bik_avsync_plan(bik, 1000u, &a) == ARC_FMT_OK);
        EXPECT(a.done == 0 && a.present_frame == 0u);
    }
    arc_bik_free(bik);
    free(f.b);

    /* Near-UINT32_MAX sample counts: expected_blocks cannot wrap to 0. */
    f = build_biki_many_empty(3u, 1u, 214500u, 20000u);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        arc_bik_audio_probe p;
        EXPECT(arc_bik_audio_probe_packet(bik, 0u, 0u, &p) ==
               ARC_FMT_OK);
        EXPECT(p.frame_len == 2048u);
        EXPECT(p.expected_samples == 4290000000u);
        EXPECT(p.expected_blocks == 2094727u);
    }
    arc_bik_free(bik);
    free(f.b);
}

/* ==================== ARC-16: integer AV-sync scaffolding ==================== */

static void t_arc16_avsync(void)
{
    bitw_t w = { { 0, 0, 0 }, 0u, 0u };
    aud_encode_header(&w, 1u, 23u);
    bw_flush(&w);
    buf_t f = build_biki_3frames_1audio(22050u, 0x0000u, w.b.b, w.b.n);
    arc_bik *bik = NULL;
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        /* pts: 0, 41, 83 ms at 24 fps; duration 42 ms; total 125 ms. */
        EXPECT(arc_bik_frame_pts_ms(bik, 0u) == 0u);
        EXPECT(arc_bik_frame_pts_ms(bik, 1u) == 41u);
        EXPECT(arc_bik_frame_pts_ms(bik, 2u) == 83u);
        EXPECT(arc_bik_frame_pts_ms(bik, 3u) == 0u);
        EXPECT(arc_bik_frame_pts_ms(NULL, 0u) == 0u);

        /* Cumulative samples: ceil(22050*i/24) for i = 0..3. */
        EXPECT(arc_bik_audio_samples_at_frame(bik, 0u, 0u) == 0u);
        EXPECT(arc_bik_audio_samples_at_frame(bik, 0u, 1u) == 919u);
        EXPECT(arc_bik_audio_samples_at_frame(bik, 0u, 2u) == 1838u);
        EXPECT(arc_bik_audio_samples_at_frame(bik, 0u, 3u) == 2757u);
        EXPECT(arc_bik_audio_samples_at_frame(bik, 0u, 4u) == 0u);
        EXPECT(arc_bik_audio_samples_at_frame(bik, 1u, 1u) == 0u);

        arc_bik_avsync a;
        EXPECT(arc_bik_avsync_plan(bik, 0u, &a) == ARC_FMT_OK);
        EXPECT(a.present_frame == 0u && a.expired_frames == 0u &&
               a.done == 0);
        EXPECT(arc_bik_avsync_plan(bik, 41u, &a) == ARC_FMT_OK);
        EXPECT(a.present_frame == 1u && a.expired_frames == 0u &&
               a.done == 0);
        EXPECT(arc_bik_avsync_plan(bik, 42u, &a) == ARC_FMT_OK);
        EXPECT(a.present_frame == 1u && a.expired_frames == 1u &&
               a.done == 0);
        EXPECT(arc_bik_avsync_plan(bik, 83u, &a) == ARC_FMT_OK);
        EXPECT(a.present_frame == 2u && a.expired_frames == 2u &&
               a.done == 0);
        EXPECT(arc_bik_avsync_plan(bik, 124u, &a) == ARC_FMT_OK);
        EXPECT(a.present_frame == 2u && a.expired_frames == 2u &&
               a.done == 0);
        EXPECT(arc_bik_avsync_plan(bik, 125u, &a) == ARC_FMT_OK);
        EXPECT(a.done == 1 && a.present_frame == 2u);
        EXPECT(arc_bik_avsync_plan(NULL, 0u, &a) == ARC_FMT_EINVAL);
        EXPECT(arc_bik_avsync_plan(bik, 0u, NULL) == ARC_FMT_EINVAL);

        /* 1000 fps edge case: ms-per-frame step < 1 -> pts collapses. */
        buf_t ff = build_biki_3frames_1audio(22050u, 0x0000u, w.b.b, w.b.n);
        write_u32_at(&ff, 28u, 1000u); /* fps_num = 1000 */
        write_u32_at(&ff, 32u, 1u);
        arc_bik *bk2 = NULL;
        EXPECT(arc_bik_open(ff.b, ff.n, &bk2) == ARC_FMT_OK);
        EXPECT(arc_bik_frame_pts_ms(bk2, 2u) == 2u);
        EXPECT(arc_bik_avsync_plan(bk2, 1u, &a) == ARC_FMT_OK);
        EXPECT(a.present_frame == 1u && a.done == 0);
        arc_bik_free(bk2);
        free(ff.b);

        /* Two frames at 24 fps: total duration is ceil(2000/24) = 84 ms,
         * not floor(pts(1)) + dur = 83 ms. */
        buf_t f2f = build_biki_many_empty(2u, 24u, 1u, 22050u);
        arc_bik *bk3 = NULL;
        EXPECT(arc_bik_open(f2f.b, f2f.n, &bk3) == ARC_FMT_OK);
        EXPECT(arc_bik_avsync_plan(bk3, 83u, &a) == ARC_FMT_OK);
        EXPECT(a.done == 0);
        EXPECT(arc_bik_avsync_plan(bk3, 84u, &a) == ARC_FMT_OK);
        EXPECT(a.done == 1);
        arc_bik_free(bk3);
        free(f2f.b);
    }
    arc_bik_free(bik);
    free(f.b);
    free(w.b.b);
}

/* ===== ARC-25: app-side audio stream (decode wiring + AV-sync clock) ===== */

static void t_arc25_audio_stream(void)
{
    arc_bik *bik = NULL;
    bitw_t w = { { 0, 0, 0 }, 0u, 0u };
    aud_encode_header(&w, 1u, 23u);
    bw_flush(&w);
    buf_t f = build_biki_3frames_1audio(22050u, 0x0000u, w.b.b, w.b.n);
    EXPECT(arc_bik_open(f.b, f.n, &bik) == ARC_FMT_OK);
    {
        /* Passthrough (src == out rate): 3 frames * 919 samples of
         * documented-silence payload with an exact audio-master clock. */
        arc_bik_audio_stream s;
        int16_t out[512 * 2];
        int n;
        int64_t total = 0;
        int all_zero = 1;
        EXPECT(arc_bik_audio_stream_open(&s, bik, 0u, 22050) == 0);
        EXPECT(arc_bik_audio_stream_eof(&s) == 0);
        while ((n = arc_bik_audio_stream_read(&s, out, 512)) > 0) {
            for (int i = 0; i < n * 2; i++) {
                if (out[i] != 0) { all_zero = 0; }
            }
            total += n;
        }
        EXPECT(total == 2757);           /* 3 * ceil(22050/24) */
        EXPECT(all_zero);
        EXPECT(arc_bik_audio_stream_read(&s, out, 16) == 0); /* stays EOF */
        EXPECT(arc_bik_audio_stream_eof(&s) == 1);
        EXPECT(s.decode_errors == 0u);
        EXPECT(s.silence_frames == 2757u);
        EXPECT(arc_bik_audio_stream_elapsed_ms(&s) == 125u);
        arc_bik_avsync av;
        EXPECT(arc_bik_avsync_plan(bik,
                                   arc_bik_audio_stream_elapsed_ms(&s),
                                   &av) == ARC_FMT_OK);
        EXPECT(av.done == 1);            /* clock == total duration */
        EXPECT(av.present_frame == 2u);
        EXPECT(arc_bik_audio_stream_src(&s, out, 4) == 0); /* adapter: EOF */
        arc_bik_audio_stream_close(&s);

        /* Fail-closed: a corrupt documented header decodes to defined
         * silence for the exact expected pacing; errors are counted. */
        static const uint8_t junk[2] = { 0xFFu, 0xFFu };
        buf_t g = build_biki_3frames_1audio(22050u, 0x0000u, junk, 2u);
        arc_bik *bk2 = NULL;
        EXPECT(arc_bik_open(g.b, g.n, &bk2) == ARC_FMT_OK);
        arc_bik_audio_stream s2;
        int64_t total2 = 0;
        EXPECT(arc_bik_audio_stream_open(&s2, bk2, 0u, 22050) == 0);
        while ((n = arc_bik_audio_stream_read(&s2, out, 512)) > 0) {
            total2 += n;
        }
        EXPECT(total2 == 2757);          /* pacing survives the bad packet */
        EXPECT(s2.decode_errors == 1u);  /* frame 0 header truncated */
        EXPECT(s2.silence_frames == 2757u);
        arc_bik_audio_stream_close(&s2);
        arc_bik_free(bk2);
        free(g.b);

        /* Open failures fail closed (no stream, no clock). */
        arc_bik_audio_stream s3;
        EXPECT(arc_bik_audio_stream_open(&s3, bik, 1u, 22050) != 0); /* no track 1 */
        EXPECT(arc_bik_audio_stream_open(&s3, bik, 0u, 0) != 0);     /* bad rate */
        EXPECT(arc_bik_audio_stream_open(NULL, bik, 0u, 22050) != 0);
        buf_t fv = build_biki_0audio();
        arc_bik *bkv = NULL;
        EXPECT(arc_bik_open(fv.b, fv.n, &bkv) == ARC_FMT_OK);
        EXPECT(arc_bik_audio_stream_open(&s3, bkv, 0u, 44100) != 0); /* no audio */
        arc_bik_free(bkv);
        free(fv.b);
    }
    arc_bik_free(bik);
    free(f.b);
    free(w.b.b);

    /* Stereo x2 upsample: channel duplication + integrated integer
     * resampler keep the documented pacing (~2x output frames). */
    {
        bitw_t w2 = { { 0, 0, 0 }, 0u, 0u };
        aud_encode_header(&w2, 2u, 23u);
        bw_flush(&w2);
        buf_t f2 = build_biki_3frames_1audio(22050u, 0x2000u, w2.b.b, w2.b.n);
        arc_bik *bk3 = NULL;
        int16_t out[512 * 2];
        int n;
        int64_t total = 0;
        EXPECT(arc_bik_open(f2.b, f2.n, &bk3) == ARC_FMT_OK);
        arc_bik_audio_stream s;
        EXPECT(arc_bik_audio_stream_open(&s, bk3, 0u, 44100) == 0);
        EXPECT(s.channels == 2);
        while ((n = arc_bik_audio_stream_read(&s, out, 512)) > 0) {
            total += n;
        }
        EXPECT(total >= 5510 && total <= 5518);
        arc_bik_audio_stream_close(&s);
        arc_bik_free(bk3);
        free(f2.b);
        free(w2.b.b);
    }
}

int main(void)
{
    t_valid_biki_and_variants();
    t_error_cases();
    t_fuzz_5000();
    t_arc16_container_hardening();
    t_arc16_audio_probe_and_fallback();
    t_arc16_overflow_pins();
    t_arc16_avsync();
    t_arc25_audio_stream();
    printf("test_fmt_bik: %s (%d failures)\n", fails ? "FAIL" : "OK", fails);
    return fails ? 1 : 0;
}
