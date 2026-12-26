/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room RAD Bink Video (BIKf / BIKg / BIKh / BIKi) container demuxer
 * and deterministic integer preview renderer (D-141 / B-035).
 *
 * Parses the BIK container header, audio track descriptors, and monotonic
 * frame offset table without any floating-point operations or reliance on
 * third-party decoder libraries. Valid BIK frames can be demuxed zero-copy
 * into audio packets and video payload views. For synthetic ARCB test frames
 * and un-decoded Bink video bitstreams, arc_bik_render_frame_argb() outputs a
 * deterministic ARGB8888 image fitted into the target framebuffer.
 *
 * SCOPE (ARC-25): what is implemented clean-room from public documentation is
 * container demux + zero-copy packet access, the documented Bink Audio header
 * subset with a defined-silence coefficient fallback, an app-side audio
 * stream (mixer voice), and the stateless AV-sync plan. The proprietary Bink
 * VIDEO bitstream (frame Huffman codewords, quantizer matrices) is NOT
 * decoded — it is not derivable from public specs; closing that needs an
 * owner decision on the source (LEGAL.md). */
#ifndef ARCPORT_FMT_BIK_H
#define ARCPORT_FMT_BIK_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

typedef struct arc_bik arc_bik;

enum {
    ARC_BIK_MAX_AUDIO_TRACKS = 256,
    ARC_BIK_MAX_DIM          = 4096,
};

typedef struct {
    char     fourcc[5];         /* "BIKf", "BIKg", "BIKh", or "BIKi" + NUL */
    uint8_t  revision;          /* 'f', 'g', 'h', or 'i'                    */
    uint32_t file_size;         /* declared file size (size field + 8)      */
    uint32_t frame_count;       /* total video frames (>= 1)                */
    uint32_t max_frame_size;    /* largest frame byte length in container   */
    uint32_t internal_frames;   /* secondary frame counter field            */
    uint32_t width;             /* coded video width in pixels              */
    uint32_t height;            /* coded video height in pixels             */
    uint32_t fps_num;           /* frame rate numerator (> 0)               */
    uint32_t fps_den;           /* frame rate denominator (> 0)             */
    uint32_t video_flags;       /* container video flags                    */
    uint32_t audio_track_count; /* audio track count (<= 256)               */
    uint32_t max_frame_size_actual; /* ARC-16: largest frame span recomputed
                                      * from the offset table deltas (the
                                      * stored largest-frame field is only an
                                      * advisory hint and may be 0)         */
} arc_bik_info;

typedef struct {
    uint32_t max_in_size;
    uint16_t sample_rate;
    uint16_t flags;
    uint32_t track_id;
    uint8_t  channels;          /* 1 = mono, 2 = stereo (flags & 0x2000)    */
} arc_bik_audio_track_info;

typedef struct {
    uint32_t       frame_index;
    int            is_keyframe;
    const uint8_t *frame_data;
    size_t         frame_len;
    const uint8_t *video_data;
    size_t         video_len;
    uint32_t       audio_packet_count;
} arc_bik_frame_view;

/* Open and validate a BIK container buffer (copies bytes so caller may free). */
int arc_bik_open(const uint8_t *buf, size_t len, arc_bik **out);
void arc_bik_free(arc_bik *bik);

/* Query container metadata and audio track descriptors. */
int arc_bik_get_info(const arc_bik *bik, arc_bik_info *out);
int arc_bik_audio_track(const arc_bik *bik, uint32_t index,
                        arc_bik_audio_track_info *out);
int arc_bik_frame_is_keyframe(const arc_bik *bik, uint32_t frame_index);
int arc_bik_frame_duration_ms(const arc_bik *bik, uint32_t *out_ms);

/* Demux frame `frame_index` into zero-copy pointers valid until arc_bik_free. */
int arc_bik_demux_frame(const arc_bik *bik, uint32_t frame_index,
                        arc_bik_frame_view *out);

/* Access an individual demuxed audio track packet inside `frame_index`. */
int arc_bik_frame_audio_packet(const arc_bik *bik, uint32_t frame_index,
                               uint32_t track_index,
                               const uint8_t **out_pkt, size_t *out_len);

/* Deterministically render `frame_index` into ARGB8888 `dst_argb` using pure
 * integer arithmetic and aspect-preserving black letterboxing. */
int arc_bik_render_frame_argb(const arc_bik *bik, uint32_t frame_index,
                              uint32_t *dst_argb, int dst_w, int dst_h,
                              int dst_stride_px);

/* ===================== ARC-16: Bink Audio subset + AV-sync =====================
 * Clean-room scope from the publicly documented format (multimedia.cx
 * "Bink Audio" / "Bink Container"): frame length thresholds by sample rate,
 * critical-band edges, 29-bit packed leading coefficients, per-band 8-bit
 * quantizer indices, frame/sample pacing from the container fps. The
 * coefficient coding itself is NOT publicly documented, so the decoder
 * verifies the documented header fields and emits a DEFINED SILENCE
 * fallback for the samples (coefficient_decode == 0 tells the caller). */

typedef struct {
    uint32_t sample_rate;         /* track descriptor sample rate (Hz)      */
    uint32_t channels;            /* 1 or 2 (track flags bit 13)            */
    uint32_t algorithm;           /* 0 = FFT/RDFT, 1 = DCT (flags bit 12)   */
    uint32_t frame_len;           /* documented 2048 / 4096 / 8192 by rate  */
    uint32_t band_count;          /* quantizer intervals = edge count - 1
                                    * (<= 26)                               */
    uint32_t band_edge[27];       /* edges[0]=1; band_edge[band_count] is
                                    * the final frame_len/2 edge           */
    uint32_t quant_idx[26];       /* per-band 8-bit index, capped at 95
                                    * (26 = the 25 documented critical-band
                                    * edges below half rate + initial edge
                                    * - 1 interval count)                  */
    uint32_t lead_coef_raw[2][2]; /* two leading 29-bit packed floats per
                                    * channel: (exp5 << 24) | (mant23 << 1)
                                    * | sign1                              */
    uint32_t expected_samples;    /* exact per-frame sample count from fps  */
    uint32_t expected_blocks;     /* ceil(expected_samples / frame_len)     */
    uint32_t blocks_parsed;       /* 0 = empty/no packet, 1 = header ok     */
    uint32_t coefficient_decode;  /* 0: coefficient coding not public ->
                                    * defined silence fallback              */
} arc_bik_audio_probe;

/* Parse the publicly documented header fields of block 0 of the audio
 * packet for `frame_index` / `track_index`. ARC_FMT_ECODEC if even the
 * documented structure is truncated/corrupt. */
int arc_bik_audio_probe_packet(const arc_bik *bik, uint32_t frame_index,
                               uint32_t track_index,
                               arc_bik_audio_probe *out);

/* Decode an audio packet to interleaved int16 PCM. Returns the exact wanted
 * sample count in *out_samples (expected_samples * channels); the payload is
 * a defined silence fallback while coefficient coding is not publicly
 * documented. ARC_FMT_ETRUNC when max_samples < wanted. */
int arc_bik_audio_decode_s16(const arc_bik *bik, uint32_t frame_index,
                             uint32_t track_index, int16_t *out_pcm,
                             size_t max_samples, size_t *out_samples);

/* Cumulative audio samples after `frame_end` complete frames for a track
 * (exact integer fps math, drift-free ceil accumulation). */
uint64_t arc_bik_audio_samples_at_frame(const arc_bik *bik,
                                        uint32_t track_index,
                                        uint32_t frame_end);

/* Presentation timestamp of a frame in ms (floor(i * fps_den * 1000 /
 * fps_num)); 0 for out-of-range indices. */
uint32_t arc_bik_frame_pts_ms(const arc_bik *bik, uint32_t frame_index);

typedef struct {
    uint32_t present_frame;   /* newest frame with pts <= audio clock       */
    uint32_t expired_frames;  /* frames whose playout window closed        */
    int      done;            /* audio clock reached the end of the movie   */
} arc_bik_avsync;

/* Stateless audio-master A/V synchronisation plan for a playback clock of
 * `audio_elapsed_ms` (pure integer arithmetic). */
int arc_bik_avsync_plan(const arc_bik *bik, uint32_t audio_elapsed_ms,
                        arc_bik_avsync *out);

/* ============ ARC-25: app-side Bink Audio stream (mixer voice) ============
 * Stateful pull source that wires arc_bik_audio_decode_s16() into the app
 * (--play-bik and splash playback) as an arc_audio_src_fn mixer voice.
 * Produces interleaved S16 stereo at `out_rate` through an integrated
 * integer linear resampler (Q16 phase; arcfmt stays libc-only, so the scheme
 * mirrors core/resample.c instead of linking it).
 *
 * Fail-closed: a packet whose documented structure is broken decodes to
 * defined silence for the frame's exact expected pacing (decode_errors
 * counts it). The delivered-output-frame clock (out_frames, atomic — the
 * mixer pulls on the audio thread while the presenter reads the clock) is
 * exposed as elapsed ms so callers drive arc_bik_avsync_plan() with the
 * stream as the audio-master A/V clock. While the Bink coefficient coding
 * remains undocumented the audible payload is defined silence — the wiring,
 * pacing, and clock are the real decode path. */

#define ARC_BIK_AU_MAX_FRAME_SAMPLES 65536u

typedef struct {
    const arc_bik *bik;         /* borrowed; must outlive the stream       */
    uint32_t       track;
    int32_t        src_rate;
    int32_t        channels;    /* 1 or 2                                 */
    int32_t        out_rate;
    uint32_t       frame;       /* next container frame to decode         */
    int16_t       *pcm;         /* one container frame, interleaved       */
    size_t         pcm_cap;     /* allocated samples                      */
    size_t         pcm_len;     /* valid samples in pcm[]                 */
    size_t         pcm_pos;     /* consumed samples                       */
    uint32_t       rs_step;     /* Q16 src frames per output frame        */
    uint32_t       rs_phase;    /* Q16 position between cur and nxt       */
    int16_t        rs_cur[2], rs_nxt[2];
    int            rs_have_cur, rs_have_nxt, rs_hold_last;
    int            eof;         /* all container frames consumed          */
    _Atomic uint64_t out_frames; /* output frames delivered (A/V clock)   */
    uint32_t       silence_frames; /* documented-silence output frames    */
    uint32_t       decode_errors;  /* broken documented structure         */
    int            opened;
} arc_bik_audio_stream;

/* Open a stream on `track` of `bik`, producing stereo S16 at `out_rate`.
 * Returns 0 on success, -1 on failure (no such track, zero rate, absurd
 * fps metadata, oversize frame, out of memory). */
int  arc_bik_audio_stream_open(arc_bik_audio_stream *s, const arc_bik *bik,
                               uint32_t track, int out_rate);

/* Pull up to `frames` interleaved S16 stereo frames at out_rate into `out`.
 * Returns frames produced (0 once the movie is exhausted). */
int  arc_bik_audio_stream_read(arc_bik_audio_stream *s, int16_t *out,
                               int frames);

/* arc_audio_src_fn adapter: `user` must be an arc_bik_audio_stream*. */
int  arc_bik_audio_stream_src(void *user, int16_t *out, int frames);

/* Non-zero once every container frame has been consumed (replay detect). */
int  arc_bik_audio_stream_eof(const arc_bik_audio_stream *s);

void arc_bik_audio_stream_close(arc_bik_audio_stream *s);

/* Audio-master clock: elapsed output milliseconds (floor, atomic load). */
uint32_t arc_bik_audio_stream_elapsed_ms(const arc_bik_audio_stream *s);

#endif /* ARCPORT_FMT_BIK_H */
