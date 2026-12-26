/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-15 (audit #13): SFX/sound-scheme mixer routing; ARC-26 (audit #13
 * rest): VFS rule tables + sample/voice sourcing — see sfx_bus.h. */
#include "core/sfx_bus.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "core/resample.h"

/* Per-event synth parameters: fundamental frequency and length in frames.
 * Every event gets a distinct (hz, frames) pair so the mixed output is a
 * deterministic, distinguishable signature per event (test-pinned).
 * ARC-26: VOICE/SCRIPT entries only apply on the documented fallback paths
 * (VOICE is silent without a VFS line; SCRIPT falls back to synth when the
 * sound id has no bank sample). */
typedef struct { uint16_t hz; uint16_t frames; } arc_sfx_def;
static const arc_sfx_def sfx_def[ARC_SFX_EVENT_COUNT] = {
    [ARC_SFX_ATTACK]  = { 196, 1400 },
    [ARC_SFX_HIT]     = { 311, 1000 },
    [ARC_SFX_DOOR]    = {  87, 2400 },
    [ARC_SFX_ITEM]    = { 466,  900 },
    [ARC_SFX_LEVELUP] = { 587, 2800 },
    [ARC_SFX_UI]      = { 698,  500 },
    [ARC_SFX_VOICE]   = { 151, 3200 }, /* unused: VFS sample or silence */
    [ARC_SFX_AMBIENT] = {  64, 4000 },
    [ARC_SFX_SCRIPT]  = {   0, 1200 },  /* hz from variant, see fire() */
    [ARC_SFX_FOOTSTEP] = { 130, 320 }
};

static const struct { int hz, frames, amp; } footstep_def[4] = {
    {  98, 280, ARC_SFX_AMP / 3 },     /* dirt / grass */
    { 185, 190, ARC_SFX_AMP / 2 },     /* stone / cobble */
    { 132, 240, ARC_SFX_AMP * 2 / 5 }, /* wood / indoor */
    { 260, 340, ARC_SFX_AMP / 3 }      /* water / mud */
};

/* SFX slot capacity: the host reserves one mixer voice for music, the bus
 * owns the rest (matched capacity, so a full table is a host guarantee). */
#define ARC_SFX_SLOTS (ARC_MIX_MAX_VOICES - 1)

/* Modelled default tracks (ARC-15 stand-ins; also the fail-closed state
 * every rule-load error keeps). Track ids are 1-based table indices. */
static const char *const k_track_default[2] = {
    "sound\\music\\arcanum.mp3",    /* id 1: menu/main screen             */
    "sound\\music\\wilderness.mp3"  /* id 2: in-game default              */
};

/* ===================== 1. rule parsing (ARC-21/22 style) ================ */

/* Range-checked i32 key parser: 0..ARC_SFX_RULE_KEY_MAX (rule keys are
 * non-negative; since ARC-34 the VOICE table addresses lines per dialog via
 * the dlg*ARC_SFX_VOICE_STRIDE+entry composite, so the bound is the full
 * non-negative i32 range — music schemes and VM sound ids stay modest and
 * oversized keys simply stay unmapped/fail-closed downstream). Defined
 * strtoll semantics — no scanf out-of-range UB. Returns 0 on success. */
#define ARC_SFX_RULE_KEY_MAX 2147483647
static int sfx_parse_key(const char **pp, int32_t *out)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '+' ) p++;                 /* no negative keys               */
    if (*p < '0' || *p > '9') return -1;
    char *end;
    errno = 0;
    long long v = strtoll(p, &end, 10);
    if (errno == ERANGE) return -1;
    if (v < 0 || v > ARC_SFX_RULE_KEY_MAX) return -1;
    *out = (int32_t)v;
    *pp = end;
    return 0;
}

int arc_sfx_rules_parse(const char *buf, size_t len, arc_sfx_rule *out,
                        int max)
{
    if (!out || max <= 0) return -1;
    if (!buf || len == 0 || len >= ARC_SFX_RULES_TEXT_MAX) return -1;
    char text[ARC_SFX_RULES_TEXT_MAX];
    memcpy(text, buf, len);
    text[len] = '\0';
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\0') return -1;   /* embedded NUL: not text */
    }
    int count = 0;
    arc_sfx_rule tmp[ARC_SFX_RULES_MAX];   /* hook r1: out stays untouched
                                            * until the WHOLE buffer parsed */
    const char *p = text;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        if (*p == '#') { /* comment line */
            while (*p && *p != '\n') p++;
            continue;
        }
        /* hook r2: cap against BOTH the caller bound and the tmp table —
         * a caller max > ARC_SFX_RULES_MAX must not overflow tmp[]. */
        if (count >= max || count >= ARC_SFX_RULES_MAX) return -1;
        int32_t key;
        if (sfx_parse_key(&p, &key) != 0) return -1;
        if (*p++ != '|') return -1;
        const char *nl = p;
        while (*nl && *nl != '\n') nl++;
        size_t plen = (size_t)(nl - p);
        if (plen > 0 && p[plen - 1] == '\r') plen--;   /* CRLF tolerated */
        if (plen == 0 || plen >= ARC_SFX_TRACK_PATH_MAX) return -1;
        for (size_t i = 0; i < plen; i++) {
            unsigned char c = (unsigned char)p[i];
            if (c < 0x20 || c == 0x7F) return -1;      /* control bytes   */
        }
        for (int i = 0; i < count; i++) {
            if (tmp[i].key == key) return -1;          /* duplicate key   */
        }
        tmp[count].key = key;
        memcpy(tmp[count].path, p, plen);
        tmp[count].path[plen] = '\0';
        count++;
        p = nl;
    }
    memcpy(out, tmp, (size_t)count * sizeof tmp[0]);
    return count;
}

/* ARC-34 (audit #13 rest): dialogue entry numbers are only unique WITHIN
 * one dialogue — a bare-entry voice key made identical line numbers of
 * different dialogs select the same recording. The voice rule key is the
 * per-dialog composite dlg_num * ARC_SFX_VOICE_STRIDE + entry_num (dlg_num
 * 0 = dialog-less lines keep the bare entry number). Returns 1 and stores
 * the key when the pair is representable (dlg >= 0, 0 <= entry < STRIDE,
 * composite within the rule-key range), else 0 — callers then treat the
 * line as unmapped (fail-closed silence). */
int arc_sfx_voice_key(int32_t dlg_num, int32_t entry_num, int32_t *key_out)
{
    if (!key_out || dlg_num < 0 || entry_num < 0 ||
        entry_num >= ARC_SFX_VOICE_STRIDE) {
        return 0;
    }
    int64_t k = (int64_t)dlg_num * ARC_SFX_VOICE_STRIDE + entry_num;
    if (k > (int64_t)ARC_SFX_RULE_KEY_MAX) return 0;
    *key_out = (int32_t)k;
    return 1;
}

/* ===================== 2. music track table (ARC-26) ==================== */

static void sfx_tracks_default(char (*paths)[ARC_SFX_TRACK_PATH_MAX],
                               int *count)
{
    *count = 2;
    for (int i = 0; i < 2; i++) {
        memcpy(paths[i], k_track_default[i], strlen(k_track_default[i]) + 1);
    }
}

/* Find `path` in a track table (1-based id) or append it; -1 when full. */
static int sfx_track_find_or_add(char (*paths)[ARC_SFX_TRACK_PATH_MAX],
                                 int *count, const char *path)
{
    for (int i = 0; i < *count && i < ARC_SFX_TRACK_MAX; i++) {
        if (strcmp(paths[i], path) == 0) return i + 1;
    }
    if (*count >= ARC_SFX_TRACK_MAX) return -1;
    size_t plen = strlen(path);
    if (plen == 0 || plen >= ARC_SFX_TRACK_PATH_MAX) return -1;
    memcpy(paths[*count], path, plen + 1);
    (*count)++;
    return *count;
}

int arc_sfx_music_rules_load(arc_sfx_bus *b, const char *buf, size_t len)
{
    if (!b) return -1;
    arc_sfx_rule rules[ARC_SFX_RULES_MAX];
    int n = arc_sfx_rules_parse(buf, len, rules, ARC_SFX_RULES_MAX);
    if (n < 0) return -1;               /* fail-closed: state untouched */
    /* hook r1: plan in scratch tables and commit ONCE — an overflow after
     * the first rows must keep the PREVIOUS state, not reset to defaults. */
    char tmp_paths[ARC_SFX_TRACK_MAX][ARC_SFX_TRACK_PATH_MAX];
    int tmp_count = 0;
    struct { int32_t scheme; int track; } tmp_rule[ARC_SFX_RULES_MAX];
    sfx_tracks_default(tmp_paths, &tmp_count);
    for (int i = 0; i < n; i++) {
        int t = sfx_track_find_or_add(tmp_paths, &tmp_count, rules[i].path);
        if (t < 0) return -1;           /* overflow: previous state kept */
        tmp_rule[i].scheme = rules[i].key;
        tmp_rule[i].track = t;
    }
    memcpy(b->track_path, tmp_paths, sizeof b->track_path);
    b->track_count = tmp_count;
    memcpy(b->music_rule, tmp_rule, (size_t)n * sizeof tmp_rule[0]);
    b->music_rule_count = n;
    return n;
}

const char *arc_sfx_track_path(const arc_sfx_bus *b, int track_id)
{
    if (!b || track_id < 1 || track_id > b->track_count ||
        track_id > ARC_SFX_TRACK_MAX) {
        return NULL;
    }
    return b->track_path[track_id - 1];
}

int arc_sfx_scheme_track(arc_sfx_bus *b, int32_t music_scheme_idx)
{
    if (!b || music_scheme_idx < 0) return 0;
    for (int i = 0; i < b->music_rule_count && i < ARC_SFX_RULES_MAX; i++) {
        if (b->music_rule[i].scheme == music_scheme_idx) {
            return b->music_rule[i].track;
        }
    }
    /* ARC-26: no candidate mapping — unmapped schemes keep the CURRENT
     * track (counted fail-closed, the caller decides the default). */
    b->scheme_unmapped++;
    return 0;
}

/* ===================== 3. VFS WAV decode + sample bank ================== */

/* Little-endian readers (byte assembly — no alignment/aliasing UB). */
static uint32_t sfx_rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t sfx_rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Resampler source feed: walks the decoded data chunk frame by frame
 * (mono is doubled to stereo; the resampler is stereo-only by contract). */
typedef struct {
    const uint8_t *data;   /* data chunk body (S16LE interleaved)         */
    size_t         frames; /* source frames                                */
    size_t         pos;    /* cursor                                       */
    int            ch;     /* 1 or 2                                       */
} sfx_wav_feed;

static int sfx_wav_src_frame(void *user, int16_t *lr)
{
    sfx_wav_feed *f = (sfx_wav_feed *)user;
    if (!f || !lr || !f->data || f->pos >= f->frames) return 0;
    const uint8_t *q = f->data + f->pos * (size_t)f->ch * 2u;
    lr[0] = (int16_t)sfx_rd_u16(q);
    lr[1] = (f->ch == 2) ? (int16_t)sfx_rd_u16(q + 2) : lr[0];
    f->pos++;
    return 1;
}

/* Decode a RIFF/WAVE buffer to interleaved stereo S16 at `out_rate`,
 * truncated at `max_frames` (documented bound). Accepted subset: PCM
 * (fmt tag 1), 1-2 channels, 8..96 kHz, 16 bits — everything else is
 * rejected fail-closed (-1, nothing allocated past the caller's reach). */
static int sfx_wav_decode(const void *buf, size_t len, int out_rate,
                          int32_t max_frames, int16_t **pcm_out,
                          int32_t *frames_out)
{
    const uint8_t *p = (const uint8_t *)buf;
    if (!buf || !pcm_out || !frames_out) return -1;
    if (out_rate < 8000 || out_rate > 96000 || max_frames <= 0) return -1;
    if (len < 12 || memcmp(p, "RIFF", 4) != 0 || memcmp(p + 8, "WAVE", 4) != 0) {
        return -1;
    }
    size_t pos = 12;
    int have_fmt = 0, have_data = 0;
    uint16_t fmt_tag = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    const uint8_t *data = NULL;
    size_t data_len = 0;
    while (pos + 8 <= len) {
        const uint8_t *cid = p + pos;
        uint32_t sz = sfx_rd_u32(p + pos + 4);
        size_t body = pos + 8;
        if (sz > len - body) return -1;            /* truncated chunk      */
        if (memcmp(cid, "fmt ", 4) == 0 && !have_fmt) {
            if (sz < 16) return -1;
            fmt_tag = sfx_rd_u16(p + body);
            ch      = sfx_rd_u16(p + body + 2);
            rate    = sfx_rd_u32(p + body + 4);
            bits    = sfx_rd_u16(p + body + 14);
            have_fmt = 1;
        } else if (memcmp(cid, "data", 4) == 0 && !have_data) {
            data = p + body;
            data_len = sz;
            have_data = 1;
        }
        pos = body + sz + (sz & 1u);               /* chunks even-aligned  */
    }
    if (!have_fmt || !have_data) return -1;
    if (fmt_tag != 1u || (ch != 1u && ch != 2u) || bits != 16u) return -1;
    if (rate < 8000u || rate > 96000u) return -1;
    size_t frame_bytes = (size_t)ch * 2u;
    if (data_len % frame_bytes != 0u || data_len / frame_bytes == 0u) {
        return -1;
    }
    size_t frames_in = data_len / frame_bytes;

    int32_t alloc;
    if (rate == (uint32_t)out_rate) {
        alloc = (int32_t)frames_in;
    } else {
        uint64_t est = (uint64_t)frames_in * (uint64_t)out_rate / rate + 32u;
        alloc = (est > (uint64_t)INT32_MAX) ? INT32_MAX : (int32_t)est;
    }
    if (alloc > max_frames) alloc = max_frames;    /* documented truncation */
    if (alloc <= 0) return -1;
    int16_t *pcm = (int16_t *)malloc(sizeof(int16_t) * 2u * (size_t)alloc);
    if (!pcm) return -1;

    if (rate == (uint32_t)out_rate) {
        for (int32_t i = 0; i < alloc; i++) {
            const uint8_t *q = data + (size_t)i * frame_bytes;
            pcm[2 * i] = (int16_t)sfx_rd_u16(q);
            pcm[2 * i + 1] = (ch == 2u) ? (int16_t)sfx_rd_u16(q + 2)
                                        : pcm[2 * i];
        }
        *pcm_out = pcm;
        *frames_out = alloc;
        return 0;
    }
    sfx_wav_feed feed = { data, frames_in, 0, (int)ch };
    arc_resampler r;
    arc_resample_init(&r, sfx_wav_src_frame, &feed, (int)rate, out_rate);
    int32_t got = 0;
    while (got < alloc) {
        int n = arc_resample_read(&r, pcm + 2 * (size_t)got, alloc - got);
        if (n <= 0) break;
        got += n;
    }
    if (got <= 0) {
        free(pcm);
        return -1;
    }
    *pcm_out = pcm;
    *frames_out = got;
    return 0;
}

static const arc_sfx_sample *sfx_bank_find(const arc_sfx_bus *b, int32_t id)
{
    for (int i = 0; i < b->sample_count && i < ARC_SFX_SAMPLE_MAX; i++) {
        if (b->sample[i].id == id && b->sample[i].pcm &&
            b->sample[i].frames > 0) {
            return &b->sample[i];
        }
    }
    return NULL;
}

static int sfx_sample_in_use(const arc_sfx_bus *b, const arc_sfx_sample *sm)
{
    for (int i = 0; i < ARC_SFX_SLOTS; i++) {
        if (b->slots[i].frames_left > 0 && b->slots[i].samp == sm) return 1;
    }
    return 0;
}

int arc_sfx_sample_store(arc_sfx_bus *b, int32_t id, const void *wav_buf,
                         size_t len)
{
    if (!b || !wav_buf || len == 0) return -1;
    int rate = b->mix ? b->mix->rate : 44100;
    int16_t *pcm = NULL;
    int32_t frames = 0;
    if (sfx_wav_decode(wav_buf, len, rate, ARC_SFX_SAMPLE_FRAMES_MAX,
                       &pcm, &frames) != 0) {
        return -1;                      /* fail-closed: synth stays */
    }
    int slot = -1;
    for (int i = 0; i < b->sample_count && i < ARC_SFX_SAMPLE_MAX; i++) {
        if (b->sample[i].id == id) { slot = i; break; }
    }
    if (slot < 0) {
        if (b->sample_count >= ARC_SFX_SAMPLE_MAX ||
            b->bank_frames + frames > ARC_SFX_BANK_FRAMES_MAX) {
            free(pcm);
            return -1;
        }
        slot = b->sample_count++;
    } else {
        if (sfx_sample_in_use(b, &b->sample[slot]) ||
            b->bank_frames - b->sample[slot].frames + frames >
                ARC_SFX_BANK_FRAMES_MAX) {
            free(pcm);
            return -1;
        }
        b->bank_frames -= b->sample[slot].frames;
        free(b->sample[slot].pcm);
    }
    b->sample[slot].id = id;
    b->sample[slot].frames = frames;
    b->sample[slot].pcm = pcm;
    b->bank_frames += frames;
    return 0;
}

int arc_sfx_voice_load(arc_sfx_bus *b, const void *wav_buf, size_t len)
{
    if (!b || !wav_buf || len == 0) return -1;
    int rate = b->mix ? b->mix->rate : 44100;
    int16_t *pcm = NULL;
    int32_t frames = 0;
    if (sfx_wav_decode(wav_buf, len, rate, ARC_SFX_SAMPLE_FRAMES_MAX,
                       &pcm, &frames) != 0) {
        return -1;
    }
    if (sfx_sample_in_use(b, &b->voice_line)) {
        free(pcm);                      /* old line still sounding: keep it */
        return -1;
    }
    free(b->voice_line.pcm);
    b->voice_line.id = 1;
    b->voice_line.frames = frames;
    b->voice_line.pcm = pcm;
    return 0;
}

void arc_sfx_voice_stop(arc_sfx_bus *b)
{
    if (!b) return;
    for (int i = 0; i < ARC_SFX_SLOTS; i++) {
        arc_sfx_slot *s = &b->slots[i];
        if (s->samp == &b->voice_line && s->frames_left > 0) {
            if (b->mix && s->voice >= 0) {
                arc_mixer_stop(b->mix, s->voice);
            }
            s->samp = NULL;
            s->samp_pos = 0;
            s->frames_left = 0;
            s->frames_total = 0;
            s->voice = -1;
        }
    }
}

void arc_sfx_bus_samples_clear(arc_sfx_bus *b)
{
    if (!b) return;
    /* hook r4: stop mixer voices pulling a sample we are about to free
     * and reset their slots — a lingering frames_left/samp pair would make
     * the sample source return 0 forever while frames_left stays > 0, so
     * in-use checks (voice load / host busy query) would reject further
     * lines permanently. */
    for (int i = 0; i < ARC_SFX_SLOTS; i++) {
        arc_sfx_slot *s = &b->slots[i];
        if (s->samp && s->frames_left > 0) {
            if (b->mix && s->voice >= 0) {
                arc_mixer_stop(b->mix, s->voice);
            }
            s->samp = NULL;
            s->samp_pos = 0;
            s->frames_left = 0;
            s->frames_total = 0;
            s->voice = -1;
        }
    }
    for (int i = 0; i < ARC_SFX_SAMPLE_MAX; i++) {
        free(b->sample[i].pcm);
        memset(&b->sample[i], 0, sizeof b->sample[i]);
    }
    b->sample_count = 0;
    b->bank_frames = 0;
    free(b->voice_line.pcm);
    memset(&b->voice_line, 0, sizeof b->voice_line);
}

/* ===================== 4. mixer sources ================================= */

/* One-shots use a square wave with a linear decay. A partial return ends
 * the voice per the mixer contract. Ambient uses a modulated triangle. */
static int arc_sfx_synth_src(void *user, int16_t *out, int frames)
{
    arc_sfx_slot *s = (arc_sfx_slot *)user;
    if (!s || !out || frames <= 0 || s->frames_left <= 0) return 0;
    if (s->loop) {
        for (int i = 0; i < frames; i++) {
            s->phase += s->phase_inc;
            int32_t wave = (int32_t)(s->phase >> 16);
            if (wave >= 32768) wave = 65535 - wave;
            wave = 2 * wave - 32767;
            /* The envelope's frame phase wraps independently of the carrier. */
            int elapsed = s->frames_total - s->frames_left;
            int lfo = elapsed < s->frames_left ? elapsed : s->frames_left;
            int32_t amp = s->amp - s->amp * lfo / (3 * s->frames_total);
            int16_t v = (int16_t)(wave * amp / 32767);
            out[2 * i]     = v;
            out[2 * i + 1] = v;
            if (--s->frames_left == 0) s->frames_left = s->frames_total;
        }
        return frames;
    }
    int n = (frames < s->frames_left) ? frames : s->frames_left;
    for (int i = 0; i < n; i++) {
        s->phase += s->phase_inc;
        int32_t a = (s->frames_total > 0)
                  ? (int32_t)((int64_t)s->amp * s->frames_left / s->frames_total)
                  : s->amp;
        int16_t v = (int16_t)(((s->phase >> 31) & 1u) ? a : -a);
        out[2 * i]     = v;
        out[2 * i + 1] = v;
        s->frames_left--;
    }
    return n;
}

/* VFS sample source (ARC-26): streams the pre-decoded stereo bank sample.
 * The slot cursor advances monotonically; a partial return ends the voice
 * per the mixer contract. Zero heap, no envelope (samples carry their own). */
static int arc_sfx_sample_src(void *user, int16_t *out, int frames)
{
    arc_sfx_slot *s = (arc_sfx_slot *)user;
    if (!s || !out || frames <= 0 || !s->samp || !s->samp->pcm) return 0;
    int left = s->samp->frames - s->samp_pos;
    if (left <= 0 || s->frames_left <= 0) return 0;
    if (frames > left) frames = left;
    memcpy(out, s->samp->pcm + 2 * (size_t)s->samp_pos,
           sizeof(int16_t) * 2u * (size_t)frames);
    s->samp_pos += frames;
    s->frames_left -= frames;
    return frames;
}

static void sfx_apply_music_gain(arc_sfx_bus *b)
{
    if (!b || !b->mix || b->music_voice < 0) return;
    arc_mixer_set_volume(b->mix, b->music_voice,
                         arc_sfx_bus_gain(b, ARC_SFX_CAT_MUSIC));
}

/* ===================== 5. bus lifecycle ================================= */

void arc_sfx_bus_init(arc_sfx_bus *b, arc_mixer *m, int music_voice)
{
    if (!b) return;
    /* NOTE: no samples_clear() here — the bus may be UNINITIALISED stack
     * memory (garbage pcm pointers); the host zeroes the session first and
     * never re-inits a bus with a loaded bank (game_sfx_ensure guards on
     * sfx.mix, explicit teardown goes through samples_clear). */
    memset(b, 0, sizeof *b);
    b->ambient_last = -1;  /* hook r1: scheme 0 must fire on the first call */
    b->ambient_slot = -1;
    b->mix = m;
    b->music_voice = music_voice;
    for (int c = 0; c < ARC_SFX_CAT_COUNT; c++) b->level[c] = ARC_SFX_LEVEL_MAX;
    for (int i = 0; i < ARC_SFX_SLOTS; i++) b->slots[i].voice = -1;
    sfx_tracks_default(b->track_path, &b->track_count);
    sfx_apply_music_gain(b);
}

void arc_sfx_bus_attach(arc_sfx_bus *b, arc_mixer *m, int music_voice)
{
    if (!b) return;
    arc_sfx_bus_ambient_stop(b);
    b->mix = m;
    b->music_voice = music_voice;
    memset(b->slots, 0, sizeof b->slots);
    for (int i = 0; i < ARC_SFX_SLOTS; i++) b->slots[i].voice = -1;
    sfx_apply_music_gain(b);
}

void arc_sfx_bus_set_music_voice(arc_sfx_bus *b, int music_voice, int apply_gain)
{
    if (!b) return;
    b->music_voice = music_voice;
    if (apply_gain) sfx_apply_music_gain(b);
}

void arc_sfx_bus_set_level(arc_sfx_bus *b, arc_sfx_cat cat, int level)
{
    if (!b || cat < 0 || cat >= ARC_SFX_CAT_COUNT) return;
    if (level < 0) level = 0;
    if (level > ARC_SFX_LEVEL_MAX) level = ARC_SFX_LEVEL_MAX;
    b->level[cat] = level;
    /* MASTER scales the music voice too (gain = cat * master), so every
     * level change retargets the live music voice gain... */
    sfx_apply_music_gain(b);
    /* ...and RUNNING SFX/VOICE voices carry the gain they were fired with —
     * retarget them as well, so a master/category mute takes effect on the
     * voices already sounding (gate round 2). Samples and the ambient loop
     * also have frames_left > 0 for their whole lifetime. */
    if (b->mix) {
        for (int i = 0; i < ARC_SFX_SLOTS; i++) {
            arc_sfx_slot *s = &b->slots[i];
            if (s->frames_left > 0 && s->voice >= 0) {
                arc_mixer_set_volume(b->mix, s->voice,
                                     arc_sfx_bus_gain(b, (arc_sfx_cat)s->cat));
            }
        }
    }
}

int32_t arc_sfx_bus_gain(const arc_sfx_bus *b, arc_sfx_cat cat)
{
    if (!b || cat <= ARC_SFX_CAT_MASTER || cat >= ARC_SFX_CAT_COUNT) return 0;
    /* Q8.8: (cat * master / MAX^2) * 256, exact in 32 bits (<= 10*10*256). */
    return (int32_t)(b->level[cat] * b->level[ARC_SFX_CAT_MASTER] * 256) /
           (ARC_SFX_LEVEL_MAX * ARC_SFX_LEVEL_MAX);
}

int arc_sfx_bus_fire(arc_sfx_bus *b, arc_sfx_event ev, int32_t variant)
{
    if (!b || !b->mix || ev < 0 || ev >= ARC_SFX_EVENT_COUNT) return -1;

    /* ARC-26: dialogue VOICE without a stored VFS line is SILENT (the
     * ARC-15 synth stand-in is removed — audit #13). Counted, never loud. */
    if (ev == ARC_SFX_VOICE &&
        (!b->voice_line.pcm || b->voice_line.frames <= 0)) {
        b->fired[ev]++;
        b->voice_miss++;
        return -1;
    }

    /* Reuse the ambient slot for scheme changes. Otherwise take a free
     * slot or steal the most-decayed one-shot (ties by lowest index). */
    int slot_i = ev == ARC_SFX_AMBIENT ? b->ambient_slot : -1;
    int steal = 0;
    if (slot_i < 0) {
        for (int i = 0; i < ARC_SFX_SLOTS; i++) {
            if (i == b->ambient_slot) continue;
            if (slot_i < 0 ||
                b->slots[i].frames_left < b->slots[slot_i].frames_left) {
                slot_i = i;
            }
            if (b->slots[i].frames_left == 0) break;
        }
        steal = b->slots[slot_i].frames_left > 0;
    }
    /* Gate round 3: stop the slot's previous mixer voice in BOTH paths. A
     * source that ended exactly on a mix boundary returned the FULL frame
     * count, so the mixer never saw the short/zero end-of-voice signal and
     * the voice is still active; reusing the slot without stopping it would
     * leave two mixer voices pulling (and double-consuming) one slot. */
    if (b->slots[slot_i].voice >= 0) {
        arc_mixer_stop(b->mix, b->slots[slot_i].voice);
    }

    const arc_sfx_def *d = &sfx_def[ev];
    arc_sfx_slot *s = &b->slots[slot_i];
    const arc_sfx_sample *sm = NULL;
    s->loop = ev == ARC_SFX_AMBIENT;

    if (ev == ARC_SFX_SCRIPT) {
        /* ARC-26: the VM sound id addresses the VFS sample bank; without a
         * bank hit the documented deterministic synth stand-in fires. */
        sm = sfx_bank_find(b, variant);
        if (!sm) b->sample_fallback++;
    } else if (ev == ARC_SFX_VOICE) {
        sm = &b->voice_line;
    } else if (ev == ARC_SFX_FOOTSTEP) {
        sm = sfx_bank_find(b, 900 + (variant & 3));
    }

    if (sm) {
        s->samp = sm;
        s->samp_pos = 0;
        s->phase = 0;
        s->phase_inc = 0;
        s->amp = 0;
        s->frames_total = sm->frames;
        s->frames_left = sm->frames;
    } else {
        int hz = d->hz;
        int frames = d->frames;
        int amp = ARC_SFX_AMP;
        if (ev == ARC_SFX_SCRIPT) {
            /* Stand-in timbre keyed to the VM sound id: deterministic,
             * distinct per id (rule-mapped samples are the real source). */
            hz = 100 + (int)(variant & 1023);
            if (hz < 40) hz = 40;
        } else if (ev == ARC_SFX_FOOTSTEP) {
            int surface = variant & 3;
            hz = footstep_def[surface].hz;
            frames = footstep_def[surface].frames;
            amp = footstep_def[surface].amp;
        } else if (s->loop) {
            hz = 52 + (int)((variant & 7) * 9);
            frames = 44100;
            amp = ARC_SFX_AMP / 12;
        }
        s->samp = NULL;
        s->samp_pos = 0;
        s->phase = 0;
        s->phase_inc = (uint32_t)(((uint64_t)(unsigned)hz << 32) /
                                  (uint64_t)(unsigned)b->mix->rate);
        s->amp = amp;
        s->frames_total = frames;
        s->frames_left = frames;
    }

    arc_sfx_cat cat = (ev == ARC_SFX_VOICE) ? ARC_SFX_CAT_VOICE : ARC_SFX_CAT_SFX;
    s->cat = (uint8_t)cat;
    int idx = arc_mixer_add(b->mix, s->samp ? arc_sfx_sample_src
                                            : arc_sfx_synth_src,
                            s, arc_sfx_bus_gain(b, cat));
    s->voice = idx;
    if (idx < 0) {
        s->frames_left = 0;
        s->loop = 0;
    }
    if (ev == ARC_SFX_AMBIENT) {
        b->ambient_slot = idx >= 0 ? slot_i : -1;
        b->ambient_last = idx >= 0 ? variant : -1;
    }
    b->fired[ev]++;
    if (steal) b->stolen[ev]++;
    return idx;
}

int arc_sfx_bus_ambient(arc_sfx_bus *b, int32_t ambient_scheme_idx)
{
    if (!b) return 0;
    if (ambient_scheme_idx < 0) {
        arc_sfx_bus_ambient_stop(b);
        return 0;
    }
    if (ambient_scheme_idx == b->ambient_last) return 0;
    return arc_sfx_bus_fire(b, ARC_SFX_AMBIENT, ambient_scheme_idx);
}

void arc_sfx_bus_ambient_stop(arc_sfx_bus *b)
{
    if (!b) return;
    if (b->ambient_slot >= 0) {
        arc_sfx_slot *s = &b->slots[b->ambient_slot];
        /* A host mixer reset can already have reassigned the voice index. */
        if (b->mix && s->voice >= 0 && b->mix->voices[s->voice].user == s)
            arc_mixer_stop(b->mix, s->voice);
        *s = (arc_sfx_slot){ .voice = -1 };
    }
    b->ambient_slot = -1;
    b->ambient_last = -1;
}
