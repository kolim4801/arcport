/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room RAD Bink Video (BIKf..BIKi) container demuxer & integer renderer. */
#include "fmt/bik.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/rdle.h"

struct arc_bik {
    arc_bik_info              info;
    uint8_t                  *data;
    size_t                    len;
    arc_bik_audio_track_info *tracks;
    uint32_t                 *frame_offsets; /* frame_count + 1 monotonic */
    uint8_t                  *keyframes;     /* frame_count boolean bytes */
};

static int bik_is_supported_magic(const uint8_t *buf)
{
    return buf[0] == 'B' && buf[1] == 'I' && buf[2] == 'K' &&
           (buf[3] == 'f' || buf[3] == 'g' || buf[3] == 'h' || buf[3] == 'i');
}

int arc_bik_open(const uint8_t *buf, size_t len, arc_bik **out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    *out = NULL;
    if (len < 4u) { return ARC_FMT_ETRUNC; }
    if (!bik_is_supported_magic(buf)) { return ARC_FMT_EMAGIC; }
    if (len < 44u) { return ARC_FMT_ETRUNC; }

    uint32_t fsz_m8          = arc_rd_u32(buf + 4);
    uint32_t frame_count     = arc_rd_u32(buf + 8);
    uint32_t max_frame_size  = arc_rd_u32(buf + 12);
    uint32_t internal_frames = arc_rd_u32(buf + 16);
    uint32_t width           = arc_rd_u32(buf + 20);
    uint32_t height          = arc_rd_u32(buf + 24);
    uint32_t fps_num         = arc_rd_u32(buf + 28);
    uint32_t fps_den         = arc_rd_u32(buf + 32);
    uint32_t video_flags     = arc_rd_u32(buf + 36);
    uint32_t audio_tracks    = arc_rd_u32(buf + 40);

    if (fsz_m8 < 36u) { return ARC_FMT_ERANGE; }
    if (frame_count == 0u || frame_count > 10000000u) { return ARC_FMT_ERANGE; }
    if (width == 0u || width > ARC_BIK_MAX_DIM ||
        height == 0u || height > ARC_BIK_MAX_DIM) {
        return ARC_FMT_ERANGE;
    }
    if (fps_num == 0u || fps_den == 0u) { return ARC_FMT_ERANGE; }
    /* ARC-16: largest-frame is only an advisory buffer hint (public doc:
     * frame lengths are the offset-table deltas); reject implausible
     * values instead of trusting them blindly. */
    if (max_frame_size > 1000000000u) { return ARC_FMT_ERANGE; }
    if (audio_tracks > ARC_BIK_MAX_AUDIO_TRACKS) { return ARC_FMT_ERANGE; }
    if ((uint64_t)fsz_m8 + 8u > (uint64_t)len) { return ARC_FMT_ETRUNC; }

    size_t audio_hdr_bytes = (size_t)audio_tracks * 12u;
    if (len - 44u < audio_hdr_bytes) { return ARC_FMT_ETRUNC; }

    /* ARC-16: a zero sample rate cannot produce a playback clock. */
    if (audio_tracks > 0u) {
        size_t rates_off = 44u + (size_t)audio_tracks * 4u;
        for (uint32_t t = 0u; t < audio_tracks; t++) {
            if (arc_rd_u16(buf + rates_off + (size_t)t * 4u) == 0u) {
                return ARC_FMT_ERANGE;
            }
        }
    }

    size_t table_off = 44u + audio_hdr_bytes;
    uint64_t table_bytes = ((uint64_t)frame_count + 1u) * 4u;
    if (table_bytes > (uint64_t)(len - table_off)) { return ARC_FMT_ETRUNC; }

    size_t data_start = table_off + (size_t)table_bytes;
    uint32_t prev_off = 0u;
    for (uint32_t i = 0u; i <= frame_count; i++) {
        uint32_t raw = arc_rd_u32(buf + table_off + (size_t)i * 4u);
        uint32_t off = raw & ~1u;
        /* ARC-16: every offset must stay inside the file. A start equal to
         * the file length is only reachable for a zero-length frame (the
         * monotonicity check plus end <= len guarantee a zero span), which
         * stays legal; anything beyond the file is rejected. */
        if ((size_t)off > len) { return ARC_FMT_ETRUNC; }
        if (i == 0u) {
            if ((size_t)off < data_start) { return ARC_FMT_ERANGE; }
        } else {
            if (off < prev_off) { return ARC_FMT_ERANGE; }
        }
        prev_off = off;
    }

    arc_bik *bik = calloc(1u, sizeof *bik);
    if (!bik) { return ARC_FMT_ENOMEM; }

    bik->data = malloc(len);
    bik->frame_offsets = malloc(((size_t)frame_count + 1u) * sizeof(uint32_t));
    bik->keyframes = malloc((size_t)frame_count);
    if (audio_tracks > 0u) {
        bik->tracks = calloc((size_t)audio_tracks, sizeof *bik->tracks);
    }
    if (!bik->data || !bik->frame_offsets || !bik->keyframes ||
        (audio_tracks > 0u && !bik->tracks)) {
        arc_bik_free(bik);
        return ARC_FMT_ENOMEM;
    }

    memcpy(bik->data, buf, len);
    bik->len = len;

    memcpy(bik->info.fourcc, buf, 4u);
    bik->info.fourcc[4] = '\0';
    bik->info.revision          = buf[3];
    bik->info.file_size         = fsz_m8 + 8u;
    bik->info.frame_count       = frame_count;
    bik->info.max_frame_size    = max_frame_size;
    bik->info.internal_frames   = internal_frames;
    bik->info.width             = width;
    bik->info.height            = height;
    bik->info.fps_num           = fps_num;
    bik->info.fps_den           = fps_den;
    bik->info.video_flags       = video_flags;
    bik->info.audio_track_count = audio_tracks;

    if (audio_tracks > 0u) {
        size_t sizes_off = 44u;
        size_t rate_off  = sizes_off + (size_t)audio_tracks * 4u;
        size_t id_off    = rate_off + (size_t)audio_tracks * 4u;
        for (uint32_t t = 0u; t < audio_tracks; t++) {
            uint16_t flags = arc_rd_u16(buf + rate_off + (size_t)t * 4u + 2u);
            bik->tracks[t].max_in_size = arc_rd_u32(buf + sizes_off + (size_t)t * 4u);
            bik->tracks[t].sample_rate = arc_rd_u16(buf + rate_off + (size_t)t * 4u);
            bik->tracks[t].flags       = flags;
            bik->tracks[t].track_id    = arc_rd_u32(buf + id_off + (size_t)t * 4u);
            bik->tracks[t].channels    = (flags & 0x2000u) ? 2u : 1u;
        }
    }

    for (uint32_t i = 0u; i <= frame_count; i++) {
        uint32_t raw = arc_rd_u32(buf + table_off + (size_t)i * 4u);
        bik->frame_offsets[i] = raw & ~1u;
        if (i < frame_count) {
            bik->keyframes[i] = (uint8_t)(raw & 1u);
        }
    }

    /* ARC-16: authoritative largest frame span from the offset deltas; the
     * stored largest-frame field stays exposed as the advisory hint it is. */
    uint32_t max_actual = 0u;
    for (uint32_t i = 0u; i < frame_count; i++) {
        uint32_t span = bik->frame_offsets[i + 1u] - bik->frame_offsets[i];
        if (span > max_actual) { max_actual = span; }
    }
    bik->info.max_frame_size_actual = max_actual;

    *out = bik;
    return ARC_FMT_OK;
}

void arc_bik_free(arc_bik *bik)
{
    if (!bik) { return; }
    free(bik->data);
    free(bik->tracks);
    free(bik->frame_offsets);
    free(bik->keyframes);
    free(bik);
}

int arc_bik_get_info(const arc_bik *bik, arc_bik_info *out)
{
    if (!bik || !out) { return ARC_FMT_EINVAL; }
    *out = bik->info;
    return ARC_FMT_OK;
}

int arc_bik_audio_track(const arc_bik *bik, uint32_t index,
                        arc_bik_audio_track_info *out)
{
    if (!bik || !out) { return ARC_FMT_EINVAL; }
    if (index >= bik->info.audio_track_count) { return ARC_FMT_ERANGE; }
    *out = bik->tracks[index];
    return ARC_FMT_OK;
}

int arc_bik_frame_is_keyframe(const arc_bik *bik, uint32_t frame_index)
{
    if (!bik || frame_index >= bik->info.frame_count) { return 0; }
    return bik->keyframes[frame_index] ? 1 : 0;
}

int arc_bik_frame_duration_ms(const arc_bik *bik, uint32_t *out_ms)
{
    if (!bik || !out_ms) { return ARC_FMT_EINVAL; }
    uint64_t num = (uint64_t)bik->info.fps_den * 1000u;
    uint64_t ms = (num + (uint64_t)bik->info.fps_num / 2u) /
                  (uint64_t)bik->info.fps_num;
    if (ms > 0xFFFFFFFFu) { ms = 0xFFFFFFFFu; } /* saturate, never wrap */
    if (ms < 1u) { ms = 1u; }
    *out_ms = (uint32_t)ms;
    return ARC_FMT_OK;
}

static int bik_walk_audio(const arc_bik *bik, uint32_t frame_index,
                          int want_track, uint32_t target_track,
                          const uint8_t **out_pkt, size_t *out_len,
                          const uint8_t **out_video, size_t *out_video_len)
{
    uint32_t off0 = bik->frame_offsets[frame_index];
    uint32_t off1 = bik->frame_offsets[frame_index + 1u];
    const uint8_t *frame = bik->data + off0;
    size_t frame_len = (size_t)(off1 - off0);
    size_t pos = 0u;

    for (uint32_t t = 0u; t < bik->info.audio_track_count; t++) {
        if (frame_len - pos < 4u) { return ARC_FMT_ETRUNC; }
        uint32_t pkt_len = arc_rd_u32(frame + pos);
        pos += 4u;
        if ((size_t)pkt_len > frame_len - pos) { return ARC_FMT_ETRUNC; }
        if (want_track && t == target_track) {
            *out_pkt = pkt_len ? (frame + pos) : NULL;
            *out_len = (size_t)pkt_len;
        }
        pos += (size_t)pkt_len;
    }

    if (out_video)     { *out_video = frame + pos; }
    if (out_video_len) { *out_video_len = frame_len - pos; }
    return ARC_FMT_OK;
}

int arc_bik_demux_frame(const arc_bik *bik, uint32_t frame_index,
                        arc_bik_frame_view *out)
{
    if (!bik || !out) { return ARC_FMT_EINVAL; }
    if (frame_index >= bik->info.frame_count) { return ARC_FMT_ERANGE; }

    memset(out, 0, sizeof *out);
    uint32_t off0 = bik->frame_offsets[frame_index];
    uint32_t off1 = bik->frame_offsets[frame_index + 1u];

    out->frame_index        = frame_index;
    out->is_keyframe        = bik->keyframes[frame_index] ? 1 : 0;
    out->frame_data         = bik->data + off0;
    out->frame_len          = (size_t)(off1 - off0);
    out->audio_packet_count = bik->info.audio_track_count;

    return bik_walk_audio(bik, frame_index, 0, 0u, NULL, NULL,
                          &out->video_data, &out->video_len);
}

int arc_bik_frame_audio_packet(const arc_bik *bik, uint32_t frame_index,
                               uint32_t track_index,
                               const uint8_t **out_pkt, size_t *out_len)
{
    if (!bik || !out_pkt || !out_len) { return ARC_FMT_EINVAL; }
    *out_pkt = NULL;
    *out_len = 0u;
    if (frame_index >= bik->info.frame_count ||
        track_index >= bik->info.audio_track_count) {
        return ARC_FMT_ERANGE;
    }
    return bik_walk_audio(bik, frame_index, 1, track_index, out_pkt, out_len,
                          NULL, NULL);
}

static uint32_t bik_fnv1a_sample(const uint8_t *p, size_t n, uint32_t seed)
{
    uint32_t h = 2166136261u ^ seed;
    size_t limit = n > 256u ? 256u : n;
    for (size_t i = 0u; i < limit; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static void bik_fill_rect(uint32_t *dst, int dst_stride,
                          int x0, int y0, int w, int h, uint32_t color)
{
    for (int y = y0; y < y0 + h; y++) {
        uint32_t *row = dst + (size_t)y * (size_t)dst_stride;
        for (int x = x0; x < x0 + w; x++) {
            row[x] = color;
        }
    }
}

int arc_bik_render_frame_argb(const arc_bik *bik, uint32_t frame_index,
                              uint32_t *dst_argb, int dst_w, int dst_h,
                              int dst_stride_px)
{
    if (!bik || !dst_argb || dst_w <= 0 || dst_h <= 0 ||
        dst_stride_px < dst_w) {
        return ARC_FMT_EINVAL;
    }
    if (frame_index >= bik->info.frame_count) { return ARC_FMT_ERANGE; }

    arc_bik_frame_view view;
    int rc = arc_bik_demux_frame(bik, frame_index, &view);
    if (rc != ARC_FMT_OK) { return rc; }

    bik_fill_rect(dst_argb, dst_stride_px, 0, 0, dst_w, dst_h, 0xFF000000u);

    int src_w = (int)bik->info.width;
    int src_h = (int)bik->info.height;
    int fit_w, fit_h;
    if ((int64_t)dst_w * (int64_t)src_h <= (int64_t)dst_h * (int64_t)src_w) {
        fit_w = dst_w;
        fit_h = (int)(((int64_t)dst_w * (int64_t)src_h) / (int64_t)src_w);
    } else {
        fit_h = dst_h;
        fit_w = (int)(((int64_t)dst_h * (int64_t)src_w) / (int64_t)src_h);
    }
    if (fit_w < 1) { fit_w = 1; }
    if (fit_h < 1) { fit_h = 1; }
    int ox = (dst_w - fit_w) / 2;
    int oy = (dst_h - fit_h) / 2;

    if (view.video_len >= 12u && memcmp(view.video_data, "ARCB", 4u) == 0) {
        uint32_t base   = arc_rd_u32(view.video_data + 4u) | 0xFF000000u;
        uint32_t accent = arc_rd_u32(view.video_data + 8u) | 0xFF000000u;
        bik_fill_rect(dst_argb, dst_stride_px, ox, oy, fit_w, fit_h, base);

        if (fit_w >= 6 && fit_h >= 6) {
            bik_fill_rect(dst_argb, dst_stride_px, ox, oy, fit_w, 2, accent);
            bik_fill_rect(dst_argb, dst_stride_px, ox, oy + fit_h - 2,
                          fit_w, 2, accent);
            bik_fill_rect(dst_argb, dst_stride_px, ox, oy, 2, fit_h, accent);
            bik_fill_rect(dst_argb, dst_stride_px, ox + fit_w - 2, oy,
                          2, fit_h, accent);
        }
        int bar_h = fit_h >= 24 ? 6 : 2;
        int prog_w = (int)(((int64_t)(frame_index + 1u) * (int64_t)fit_w) /
                           (int64_t)bik->info.frame_count);
        if (prog_w < 1) { prog_w = 1; }
        bik_fill_rect(dst_argb, dst_stride_px,
                      ox, oy + fit_h - bar_h, prog_w, bar_h, accent);
        return ARC_FMT_OK;
    }

    /* Deterministic zero-float dark-bronze letterboxed preview for encoded Bink
     * video payloads when proprietary Bink video compression isn't decoded. */
    uint32_t seed = (frame_index + 1u) * 2654435761u ^
                    ((uint32_t)bik->info.revision << 24);
    uint32_t h = bik_fnv1a_sample(view.video_data, view.video_len, seed);

    for (int y = 0; y < fit_h; y++) {
        uint32_t *row = dst_argb + (size_t)(oy + y) * (size_t)dst_stride_px + ox;
        int band = (y * 16) / fit_h;
        int dist_mid = y > fit_h / 2 ? (y - fit_h / 2) : (fit_h / 2 - y);
        int vig = 24 - (dist_mid * 16) / (fit_h / 2 + 1);
        int shimmer = (int)(((h >> (band & 15)) ^ (uint32_t)(y * 13)) & 7u);
        int r = 20 + vig + shimmer;
        int g = 14 + (vig * 3) / 4 + shimmer / 2;
        int b = 10 + vig / 2;
        uint32_t px = 0xFF000000u |
                      ((uint32_t)r << 16) |
                      ((uint32_t)g << 8) |
                      (uint32_t)b;
        for (int x = 0; x < fit_w; x++) {
            row[x] = px;
        }
    }

    if (fit_w >= 16 && fit_h >= 16) {
        bik_fill_rect(dst_argb, dst_stride_px, ox, oy, fit_w, 2, 0xFF8C6B3Bu);
        bik_fill_rect(dst_argb, dst_stride_px, ox, oy + fit_h - 2,
                      fit_w, 2, 0xFF8C6B3Bu);
        bik_fill_rect(dst_argb, dst_stride_px, ox, oy, 2, fit_h, 0xFF8C6B3Bu);
        bik_fill_rect(dst_argb, dst_stride_px, ox + fit_w - 2, oy,
                      2, fit_h, 0xFF8C6B3Bu);

        /* Subtle keyframe pip in top-right corner + progress bar at bottom. */
        if (view.is_keyframe) {
            bik_fill_rect(dst_argb, dst_stride_px, ox + fit_w - 10, oy + 4,
                          6, 6, 0xFFE8C87Au);
        }
        int bar_h = fit_h >= 40 ? 4 : 2;
        int inner_w = fit_w - 8;
        int prog_w = (int)(((int64_t)(frame_index + 1u) * (int64_t)inner_w) /
                           (int64_t)bik->info.frame_count);
        if (prog_w < 1) { prog_w = 1; }
        bik_fill_rect(dst_argb, dst_stride_px, ox + 4, oy + fit_h - bar_h - 4,
                      inner_w, bar_h, 0xFF2B2014u);
        bik_fill_rect(dst_argb, dst_stride_px, ox + 4, oy + fit_h - bar_h - 4,
                      prog_w, bar_h, 0xFFE8C87Au);
    }

    return ARC_FMT_OK;
}

/* ============ ARC-16: documented Bink Audio subset + AV-sync ============ */

/* Public format reference: multimedia.cx "Bink Audio" / "Bink Container".
 * Clean-room scope: only fields published there are parsed. The transform
 * coefficient coding is not publicly documented, so the decode path
 * verifies the documented block header and falls back to defined silence. */

static const uint16_t bik_crit_freq[25] = {
    100u, 200u, 300u, 400u, 510u, 630u, 770u, 920u, 1080u, 1270u, 1480u,
    1720u, 2000u, 2320u, 2700u, 3150u, 3700u, 4400u, 5300u, 6400u, 7700u,
    9500u, 12000u, 15500u, 24500u
};

static uint32_t bik_audio_frame_len(uint32_t rate)
{
    if (rate < 22050u) { return 2048u; }
    if (rate < 44100u) { return 4096u; }
    return 8192u;
}

/* Critical-band edges below half the sample rate; band_count intervals. */
static uint32_t bik_audio_band_edges(uint32_t rate, uint32_t frame_len,
                                     uint32_t *edges, uint32_t max_edges)
{
    uint32_t half = (rate + 1u) / 2u;
    uint32_t n = 1u;
    edges[0] = 1u;
    for (uint32_t i = 0u; i < 25u && n < max_edges; i++) {
        if (bik_crit_freq[i] >= half) { break; }
        uint64_t e = ((uint64_t)bik_crit_freq[i] *
                      (uint64_t)(frame_len / 2u)) / (uint64_t)half;
        if (e < 1u) { e = 1u; }
        edges[n++] = (uint32_t)e;
    }
    if (n < max_edges) { edges[n++] = frame_len / 2u; }
    return n;
}

/* LSB-first bit reader (bitstream order follows the container family's
 * documented little-endian byte/word convention). */
typedef struct {
    const uint8_t *p;
    size_t         n;
    size_t         bit;
} bik_bits;

static int bik_bits_get(bik_bits *b, uint32_t nbits, uint32_t *out)
{
    if ((uint64_t)b->bit + (uint64_t)nbits > (uint64_t)b->n * 8u) {
        return ARC_FMT_ECODEC;
    }
    uint32_t v = 0u;
    for (uint32_t k = 0u; k < nbits; k++) {
        uint32_t bit = ((uint32_t)b->p[b->bit >> 3] >> (b->bit & 7u)) & 1u;
        v |= bit << k;
        b->bit++;
    }
    *out = v;
    return ARC_FMT_OK;
}

/* ceil(rate * fps_den * frames / fps_num) — exact, drift-free accumulation.
 * Returns nonzero (fail closed) if the product would overflow uint64_t. */
static int bik_cum_samples(const arc_bik_info *inf, uint32_t rate,
                           uint32_t frames_done, uint64_t *out)
{
    uint64_t a = (uint64_t)rate * (uint64_t)inf->fps_den;
    if (frames_done != 0u && a > UINT64_MAX / (uint64_t)frames_done) {
        return 1;
    }
    uint64_t prod = a * (uint64_t)frames_done;
    if (prod > UINT64_MAX - ((uint64_t)inf->fps_num - 1u)) {
        return 1;
    }
    *out = (prod + (uint64_t)inf->fps_num - 1u) / (uint64_t)inf->fps_num;
    return 0;
}

uint64_t arc_bik_audio_samples_at_frame(const arc_bik *bik,
                                        uint32_t track_index,
                                        uint32_t frame_end)
{
    if (!bik || track_index >= bik->info.audio_track_count ||
        frame_end > bik->info.frame_count) {
        return 0u;
    }
    arc_bik_audio_track_info tr;
    if (arc_bik_audio_track(bik, track_index, &tr) != ARC_FMT_OK) {
        return 0u;
    }
    uint64_t v = 0u;
    if (bik_cum_samples(&bik->info, tr.sample_rate, frame_end, &v) != 0) {
        return 0u; /* absurd clock parameters: fail closed */
    }
    return v;
}

int arc_bik_audio_probe_packet(const arc_bik *bik, uint32_t frame_index,
                               uint32_t track_index,
                               arc_bik_audio_probe *out)
{
    if (!bik || !out) { return ARC_FMT_EINVAL; }
    if (frame_index >= bik->info.frame_count ||
        track_index >= bik->info.audio_track_count) {
        return ARC_FMT_ERANGE;
    }
    arc_bik_audio_track_info tr;
    int rc = arc_bik_audio_track(bik, track_index, &tr);
    if (rc != ARC_FMT_OK) { return rc; }

    memset(out, 0, sizeof *out);
    out->sample_rate = tr.sample_rate;
    out->channels    = tr.channels;
    out->algorithm   = (tr.flags & 0x1000u) ? 1u : 0u;
    out->frame_len   = bik_audio_frame_len(tr.sample_rate);
    {
        /* Quantizers apply to the intervals BETWEEN consecutive edges
         * (including the final frame_len/2 edge), so band_count is the
         * edge count minus one. */
        uint32_t edges_n = bik_audio_band_edges(tr.sample_rate,
                                                out->frame_len,
                                                out->band_edge, 27u);
        out->band_count = edges_n - 1u;
    }
    {
        uint64_t samples_hi = 0u;
        uint64_t samples_lo = 0u;
        if (bik_cum_samples(&bik->info, tr.sample_rate, frame_index + 1u,
                            &samples_hi) != 0 ||
            bik_cum_samples(&bik->info, tr.sample_rate, frame_index,
                            &samples_lo) != 0 ||
            samples_hi - samples_lo > 0xFFFFFFFFu) {
            return ARC_FMT_ERANGE; /* absurd clock: fail closed */
        }
        out->expected_samples = (uint32_t)(samples_hi - samples_lo);
        /* 64-bit math: UINT32_MAX-sized sample counts cannot wrap. */
        out->expected_blocks = (uint32_t)(
            ((uint64_t)out->expected_samples + out->frame_len - 1u) /
            out->frame_len);
    }
    out->coefficient_decode = 0u; /* not publicly documented */

    const uint8_t *pkt = NULL;
    size_t pkt_len = 0u;
    rc = arc_bik_frame_audio_packet(bik, frame_index, track_index,
                                    &pkt, &pkt_len);
    if (rc != ARC_FMT_OK) { return rc; }
    if (!pkt || pkt_len == 0u) { return ARC_FMT_OK; } /* legal empty packet */

    bik_bits b = { pkt, pkt_len, 0u };
    for (uint32_t ch = 0u; ch < tr.channels && ch < 2u; ch++) {
        for (uint32_t c = 0u; c < 2u; c++) {
            uint32_t e = 0u, m = 0u, s = 0u;
            if (bik_bits_get(&b, 5u, &e) != ARC_FMT_OK ||
                bik_bits_get(&b, 23u, &m) != ARC_FMT_OK ||
                bik_bits_get(&b, 1u, &s) != ARC_FMT_OK) {
                return ARC_FMT_ECODEC;
            }
            out->lead_coef_raw[ch][c] = (e << 24) | (m << 1) | s;
        }
    }
    for (uint32_t i = 0u; i < out->band_count; i++) {
        uint32_t q = 0u;
        if (bik_bits_get(&b, 8u, &q) != ARC_FMT_OK) { return ARC_FMT_ECODEC; }
        out->quant_idx[i] = q > 95u ? 95u : q;
    }
    out->blocks_parsed = 1u;
    return ARC_FMT_OK;
}

int arc_bik_audio_decode_s16(const arc_bik *bik, uint32_t frame_index,
                             uint32_t track_index, int16_t *out_pcm,
                             size_t max_samples, size_t *out_samples)
{
    if (!bik || !out_samples) { return ARC_FMT_EINVAL; }
    arc_bik_audio_probe p;
    int rc = arc_bik_audio_probe_packet(bik, frame_index, track_index, &p);
    if (rc != ARC_FMT_OK) { return rc; }

    uint64_t want = (uint64_t)p.expected_samples * p.channels;
    *out_samples = (size_t)want;
    if (want > (uint64_t)max_samples) { return ARC_FMT_ETRUNC; }
    if (!out_pcm && want > 0u) { return ARC_FMT_EINVAL; }

    /* Defined fallback: the coefficient coding is not publicly documented,
     * so verified packets decode to silence until that gap is closed with a
     * clean-room source. The audio clock still advances by the exact wanted
     * sample count, keeping A/V synchronisation measurable. */
    if (p.coefficient_decode == 0u || p.blocks_parsed == 0u) {
        if (out_pcm) { memset(out_pcm, 0, (size_t)want * sizeof *out_pcm); }
        return ARC_FMT_OK;
    }
    return ARC_FMT_ECODEC; /* reserved for a future real coefficient path */
}

/* Full-precision presentation timestamp; saturates at UINT64_MAX instead
 * of ever wrapping. */
static uint64_t bik_pts_ms_u64(const arc_bik *bik, uint32_t frame_index)
{
    uint64_t a = (uint64_t)frame_index * (uint64_t)bik->info.fps_den;
    if (a > (UINT64_MAX - 999u) / 1000u) { return UINT64_MAX; }
    return (a * 1000u) / (uint64_t)bik->info.fps_num;
}

uint32_t arc_bik_frame_pts_ms(const arc_bik *bik, uint32_t frame_index)
{
    if (!bik || frame_index >= bik->info.frame_count) { return 0u; }
    uint64_t v = bik_pts_ms_u64(bik, frame_index);
    return v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)v;
}

int arc_bik_avsync_plan(const arc_bik *bik, uint32_t audio_elapsed_ms,
                        arc_bik_avsync *out)
{
    if (!bik || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);

    uint32_t n = bik->info.frame_count;
    uint32_t last = n - 1u;

    /* pts(i) = floor(i * fps_den * 1000 / fps_num); closed-form inverses
     * (no per-frame loop): floor(i*D) <= c  <=>  i <= ((c+1)*num - 1)/step. */
    uint64_t num  = (uint64_t)bik->info.fps_num;
    uint64_t step = (uint64_t)bik->info.fps_den * 1000u;
    uint64_t clock = (uint64_t)audio_elapsed_ms;
    uint64_t dur = (step + num - 1u) / num; /* ceil, full precision */

    uint64_t due = ((clock + 1u) * num - 1u) / step;
    if (due > (uint64_t)last) { due = last; }
    out->present_frame = (uint32_t)due;

    if (clock >= dur) {
        uint64_t exp_i = ((clock - dur + 1u) * num - 1u) / step;
        if (exp_i > (uint64_t)last) { exp_i = last; }
        out->expired_frames = (uint32_t)exp_i + 1u;
    }

    /* End of movie = rounded-up total duration ceil(n * den * 1000 / num),
     * consistent with the ceil-accumulating audio sample clock (never
     * floor(pts of last frame) + duration, which ends playback early). */
    if ((uint64_t)n > (UINT64_MAX - (num - 1u)) / step) {
        out->done = 0; /* absurd clock: never report a premature end */
    } else {
        uint64_t total = ((uint64_t)n * step + num - 1u) / num;
        out->done = clock >= total ? 1 : 0;
    }
    /* The frame being presented is never expired while the movie runs;
     * only after done() may every playout window count as closed. */
    if (!out->done && out->expired_frames > out->present_frame) {
        out->expired_frames = out->present_frame;
    }
    return ARC_FMT_OK;
}

/* ============ ARC-25: app-side Bink Audio stream (mixer voice) ============
 * Same Q16 linear scheme as core/resample.c, re-implemented here because
 * arcfmt is deliberately libc-only (no arccore dependency, D-033 layering).
 * All state lives in arc_bik_audio_stream; no allocation on the pull path. */

static void bik_au_satur_add(uint32_t *acc, uint64_t v)
{
    uint64_t t = (uint64_t)*acc + v;
    *acc = t > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)t;
}

/* Decode the next container frame into s->pcm (defined silence on any
 * broken documented structure) and advance the frame cursor. Pull-thread
 * only. */
static void bik_au_load_frame(arc_bik_audio_stream *s)
{
    if (s->frame >= s->bik->info.frame_count) {
        s->eof = 1;
        s->pcm_len = 0u;
        return;
    }
    size_t got = 0u;
    int rc = arc_bik_audio_decode_s16(s->bik, s->frame, s->track,
                                      s->pcm, s->pcm_cap, &got);
    uint64_t hi = arc_bik_audio_samples_at_frame(s->bik, s->track,
                                                 s->frame + 1u);
    uint64_t lo = arc_bik_audio_samples_at_frame(s->bik, s->track,
                                                 s->frame);
    uint64_t want = (hi > lo ? hi - lo : 0u) * (uint64_t)s->channels;
    if (rc != ARC_FMT_OK) {
        /* Fail-closed (ARC-25): a packet whose documented structure is
         * broken still paces as defined silence for its exact expected
         * sample count, so the audio clock and the AV-sync plan stay
         * truthful. */
        size_t n = want <= s->pcm_cap ? (size_t)want : s->pcm_cap;
        memset(s->pcm, 0, n * sizeof *s->pcm);
        s->pcm_len = n;
        s->decode_errors++;
        bik_au_satur_add(&s->silence_frames, (uint64_t)n /
                                               (uint64_t)s->channels);
    } else {
        s->pcm_len = got;
        arc_bik_audio_probe pr;
        if (arc_bik_audio_probe_packet(s->bik, s->frame, s->track, &pr) ==
                ARC_FMT_OK &&
            pr.coefficient_decode == 0u) {
            bik_au_satur_add(&s->silence_frames,
                             (uint64_t)got / (uint64_t)s->channels);
        }
    }
    s->frame++;
}

/* Pull one source stereo frame (mono is duplicated). 0 at end of movie. */
static int bik_au_pull_src(arc_bik_audio_stream *s, int16_t lr[2])
{
    for (;;) {
        if (s->pcm_pos + (size_t)s->channels <= s->pcm_len) {
            size_t i = s->pcm_pos;
            lr[0] = s->pcm[i];
            lr[1] = (s->channels == 2) ? s->pcm[i + 1u] : s->pcm[i];
            s->pcm_pos += (size_t)s->channels;
            return 1;
        }
        if (s->eof) { return 0; }
        s->pcm_pos = 0u;
        bik_au_load_frame(s);
    }
}

int arc_bik_audio_stream_open(arc_bik_audio_stream *s, const arc_bik *bik,
                              uint32_t track, int out_rate)
{
    if (!s || !bik || out_rate <= 0) { return -1; }
    arc_bik_audio_track_info tr;
    if (arc_bik_audio_track(bik, track, &tr) != ARC_FMT_OK ||
        tr.sample_rate == 0u) {
        return -1;
    }
    const arc_bik_info *inf = &bik->info;
    if (inf->frame_count == 0u || inf->fps_num == 0u || inf->fps_den == 0u) {
        return -1;
    }
    memset(s, 0, sizeof *s);
    int ch = (tr.flags & 0x2000u) ? 2 : 1;
    /* Max interleaved samples of any single container frame: the ceil
     * accumulation diff never exceeds ceil(rate*den/num) per frame. */
    uint64_t per = ((uint64_t)tr.sample_rate * (uint64_t)inf->fps_den +
                    (uint64_t)inf->fps_num - 1u) / (uint64_t)inf->fps_num;
    if (per == 0u) { per = 1u; }
    uint64_t cap = per * (uint64_t)ch;
    if (cap > ARC_BIK_AU_MAX_FRAME_SAMPLES) { return -1; }
    s->pcm = malloc((size_t)cap * sizeof *s->pcm);
    if (!s->pcm) { return -1; }
    atomic_init(&s->out_frames, 0u);
    s->bik       = bik;
    s->track     = track;
    s->src_rate  = (int32_t)tr.sample_rate;
    s->channels  = ch;
    s->out_rate  = out_rate;
    s->pcm_cap   = (size_t)cap;
    s->rs_step   = (uint32_t)(((uint64_t)tr.sample_rate << 16) /
                              (uint64_t)out_rate);
    if (s->rs_step == 0u) { s->rs_step = 1u; } /* extreme upsample floor */
    s->opened = 1;
    return 0;
}

int arc_bik_audio_stream_read(arc_bik_audio_stream *s, int16_t *out,
                              int frames)
{
    if (!s || !s->opened || !out || frames <= 0) { return 0; }
    int produced = 0;
    while (produced < frames) {
        if (!s->rs_have_cur) {
            if (!bik_au_pull_src(s, s->rs_cur)) { break; }
            s->rs_have_cur = 1;
        }
        if (!s->rs_have_nxt) {
            int16_t t[2];
            if (!bik_au_pull_src(s, t)) {
                /* End of source: hold the last frame once so the final
                 * source frame is still emitted, then stop. */
                s->rs_nxt[0] = s->rs_cur[0];
                s->rs_nxt[1] = s->rs_cur[1];
                s->rs_hold_last = 1;
            } else {
                s->rs_nxt[0] = t[0];
                s->rs_nxt[1] = t[1];
            }
            s->rs_have_nxt = 1;
        }
        for (int c = 0; c < 2; c++) {
            int32_t d = (int32_t)s->rs_nxt[c] - (int32_t)s->rs_cur[c];
            out[(size_t)produced * 2u + (size_t)c] = (int16_t)(
                (int32_t)s->rs_cur[c] + ((d * (int32_t)s->rs_phase) >> 16));
        }
        produced++;
        s->rs_phase += s->rs_step;
        while (s->rs_phase >= 65536u) {
            s->rs_phase -= 65536u;
            s->rs_cur[0] = s->rs_nxt[0];
            s->rs_cur[1] = s->rs_nxt[1];
            s->rs_have_nxt = 0;
            if (s->rs_hold_last) {
                s->rs_have_cur = 0;
                s->rs_hold_last = 0;
                break;
            }
            int16_t t2[2];
            if (!bik_au_pull_src(s, t2)) {
                s->rs_nxt[0] = s->rs_cur[0];
                s->rs_nxt[1] = s->rs_cur[1];
                s->rs_hold_last = 1;
                s->rs_have_nxt = 1;
            } else {
                s->rs_nxt[0] = t2[0];
                s->rs_nxt[1] = t2[1];
                s->rs_have_nxt = 1;
            }
        }
    }
    atomic_fetch_add_explicit(&s->out_frames, (uint64_t)produced,
                              memory_order_relaxed);
    return produced;
}

int arc_bik_audio_stream_src(void *user, int16_t *out, int frames)
{
    return arc_bik_audio_stream_read((arc_bik_audio_stream *)user,
                                     out, frames);
}

int arc_bik_audio_stream_eof(const arc_bik_audio_stream *s)
{
    return (s && s->opened && s->eof) ? 1 : 0;
}

void arc_bik_audio_stream_close(arc_bik_audio_stream *s)
{
    if (!s) { return; }
    free(s->pcm);
    memset(s, 0, sizeof *s);
}

uint32_t arc_bik_audio_stream_elapsed_ms(const arc_bik_audio_stream *s)
{
    if (!s || !s->opened || s->out_rate <= 0) { return 0u; }
    uint64_t f = atomic_load_explicit(&s->out_frames, memory_order_relaxed);
    return (uint32_t)((f * 1000u) / (uint64_t)s->out_rate);
}
