/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-15 (audit #13): deterministic Event->Mixer routing tests.
 * ARC-26 (audit #13 rest): VFS data-sourcing tests — rule parsing, music
 * track table, WAV sample bank, dialogue voice.
 * ARC-34 (audit #13 rest): per-dialog voice composite keys + the bank-hit
 * confirmation contract the VM PlaySound host hook relies on.
 *
 * Everything runs OFFLINE against the integer software mixer: fire an event,
 * pull frames with arc_mixer_mix, assert on the rendered S16 stereo buffer.
 * No audio device, no SDL, no game data — byte-deterministic (R11/D-025).
 * WAV fixtures are built in memory (LEGAL §6: no .wav ever committed). */
#include "core/sfx_bus.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int fail_count = 0;
#define CHECK(cond) do { if (!(cond)) { fail_count++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define RATE      44100
#define BUF_FRAMES 8192

/* Constant DC source that never ends (music-voice stand-in). */
static int dc_src(void *user, int16_t *out, int frames)
{
    (void)user;
    for (int i = 0; i < frames; i++) { out[2*i] = 1000; out[2*i+1] = 1000; }
    return frames;
}

static int64_t buf_energy(const int16_t *b, int frames)
{
    int64_t e = 0;
    for (int i = 0; i < frames * 2; i++) {
        int32_t s = b[i];
        e += (int64_t)s * s;
    }
    return e;
}

static int32_t buf_peak(const int16_t *b, int frames)
{
    int32_t p = 0;
    for (int i = 0; i < frames * 2; i++) {
        int32_t s = b[i] < 0 ? -(int32_t)b[i] : b[i];
        if (s > p) p = s;
    }
    return p;
}

/* Fire `ev` on a fresh mixer+bus at the given SFX/VOICE level and render
 * BUF_FRAMES frames into `out`. Returns the mixer voice index. */
static int render_event(int16_t *out, arc_sfx_event ev, int32_t variant,
                        arc_sfx_cat cat, int level)
{
    arc_mixer m;
    arc_sfx_bus b;
    memset(out, 0, BUF_FRAMES * 2 * sizeof(int16_t));
    arc_mixer_init(&m, RATE);
    arc_sfx_bus_init(&b, &m, -1);
    arc_sfx_bus_set_level(&b, cat, level);
    int idx = arc_sfx_bus_fire(&b, ev, variant);
    arc_mixer_mix(&m, out, BUF_FRAMES);
    return idx;
}

/* ---- in-memory WAV builder (canonical 44-byte PCM header, S16LE) ------- */
static void put16(uint8_t *p, unsigned v) { p[0] = v & 0xFFu; p[1] = (v >> 8) & 0xFFu; }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xFFu; p[1] = (v >> 8) & 0xFFu;
    p[2] = (v >> 16) & 0xFFu; p[3] = (v >> 24) & 0xFFu;
}
static size_t build_wav(uint8_t *out, size_t cap, int rate, int ch,
                        const int16_t *frames, int nframes)
{
    size_t data = (size_t)nframes * (size_t)ch * 2u;
    size_t total = 44 + data;
    if (!out || !frames || cap < total || total < data) return 0;
    memcpy(out, "RIFF", 4); put32(out + 4, (uint32_t)(total - 8));
    memcpy(out + 8, "WAVE", 4);
    memcpy(out + 12, "fmt ", 4); put32(out + 16, 16);
    put16(out + 20, 1); put16(out + 22, (unsigned)ch);
    put32(out + 24, (uint32_t)rate);
    put32(out + 28, (uint32_t)rate * (uint32_t)ch * 2u);
    put16(out + 32, (unsigned)ch * 2u); put16(out + 34, 16);
    memcpy(out + 36, "data", 4); put32(out + 40, (uint32_t)data);
    for (int i = 0; i < nframes * ch; i++) {
        put16(out + 44 + 2 * (size_t)i, (unsigned)(uint16_t)frames[i]);
    }
    return total;
}

int main(void)
{
    /* ---- 1. volume rules (settings-inventory: music/voice/effects 5) ------ */
    {
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(b.level[ARC_SFX_CAT_MASTER] == ARC_SFX_LEVEL_MAX);
        CHECK(arc_sfx_bus_gain(&b, ARC_SFX_CAT_MUSIC) == 256);   /* 10*10 */
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MUSIC, 5);         /* handheld */
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_VOICE, 5);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_SFX, 5);
        CHECK(arc_sfx_bus_gain(&b, ARC_SFX_CAT_MUSIC) == 128);   /* 5*10 */
        CHECK(arc_sfx_bus_gain(&b, ARC_SFX_CAT_VOICE) == 128);
        CHECK(arc_sfx_bus_gain(&b, ARC_SFX_CAT_SFX) == 128);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MASTER, 0);
        CHECK(arc_sfx_bus_gain(&b, ARC_SFX_CAT_SFX) == 0);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MASTER, 99);       /* clamp */
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_SFX, -3);
        CHECK(b.level[ARC_SFX_CAT_MASTER] == ARC_SFX_LEVEL_MAX);
        CHECK(b.level[ARC_SFX_CAT_SFX] == 0);
        CHECK(arc_sfx_bus_gain(&b, ARC_SFX_CAT_SFX) == 0);
        CHECK(arc_sfx_bus_gain(&b, ARC_SFX_CAT_MASTER) == 0);    /* invalid */
    }

    /* ---- 2. every synth gameplay event reaches the mixer, distinct ------ */
    /* ARC-26: ARC_SFX_VOICE is no longer a synth event (VFS sample or
     * silence, see section 16) and moved out of the signature table. */
    {
        static const arc_sfx_event evs[] = {
            ARC_SFX_ATTACK, ARC_SFX_HIT, ARC_SFX_DOOR, ARC_SFX_ITEM,
            ARC_SFX_LEVELUP, ARC_SFX_UI, ARC_SFX_AMBIENT
        };
        static int16_t sigs[sizeof evs / sizeof evs[0]][BUF_FRAMES * 2];
        const int n = (int)(sizeof evs / sizeof evs[0]);
        for (int i = 0; i < n; i++) {
            int idx = render_event(sigs[i], evs[i], 0, ARC_SFX_CAT_SFX,
                                   ARC_SFX_LEVEL_MAX);
            CHECK(idx >= 0);                                   /* routed     */
            CHECK(buf_energy(sigs[i], BUF_FRAMES) > 0);        /* audible    */
        }
        for (int i = 0; i < n; i++)                            /* pairwise   */
            for (int j = i + 1; j < n; j++)
                CHECK(memcmp(sigs[i], sigs[j], sizeof sigs[0]) != 0);
    }

    /* ---- 3. voices end; re-mix after the tail is silence ------------------ */
    {
        int16_t buf[BUF_FRAMES * 2];
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        arc_sfx_bus_fire(&b, ARC_SFX_DOOR, 0);          /* 2400 frames       */
        arc_mixer_mix(&m, buf, BUF_FRAMES);
        CHECK(buf_energy(buf, BUF_FRAMES) > 0);
        arc_mixer_mix(&m, buf, BUF_FRAMES);             /* voice exhausted   */
        CHECK(buf_energy(buf, BUF_FRAMES) == 0);
        CHECK(!arc_mixer_active(&m));
    }

    /* ---- 4. category volume scales the render deterministically ----------- */
    {
        int16_t b10[BUF_FRAMES * 2], b5[BUF_FRAMES * 2], b0[BUF_FRAMES * 2];
        render_event(b10, ARC_SFX_ATTACK, 0, ARC_SFX_CAT_SFX, 10);
        render_event(b5,  ARC_SFX_ATTACK, 0, ARC_SFX_CAT_SFX, 5);
        render_event(b0,  ARC_SFX_ATTACK, 0, ARC_SFX_CAT_SFX, 0);
        int32_t p10 = buf_peak(b10, BUF_FRAMES);
        int32_t p5  = buf_peak(b5, BUF_FRAMES);
        CHECK(p10 == ARC_SFX_AMP);                      /* 9000 at unity     */
        CHECK(p10 - 2 * p5 <= 2 && 2 * p5 - p10 <= 2);  /* half gain         */
        CHECK(buf_energy(b0, BUF_FRAMES) == 0);         /* muted, still fired*/
        /* ARC-26: VOICE without a stored VFS line is SILENT (fail-closed,
         * counted) — the ARC-15 VOICE synth stand-in is removed. */
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_VOICE, 0);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_VOICE, 0) == -1);
        CHECK(b.fired[ARC_SFX_VOICE] == 1);
        CHECK(b.voice_miss == 1);
    }

    /* ---- 5. music voice gain retarget (live volume change) ---------------- */
    {
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        int mv = arc_mixer_add(&m, dc_src, NULL, ARC_MIX_UNITY_VOLUME);
        arc_sfx_bus_init(&b, &m, mv);
        CHECK(m.voices[mv].volume == 256);              /* level 10*10       */
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MUSIC, 5);
        CHECK(m.voices[mv].volume == 128);              /* handheld setting  */
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MASTER, 0);
        CHECK(m.voices[mv].volume == 0);
        arc_sfx_bus_attach(&b, &m, mv);                 /* rebind keeps gain */
        CHECK(m.voices[mv].volume == 0);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MASTER, 10);
        CHECK(m.voices[mv].volume == 128);
    }

    /* Rebind music while an ambient SFX slot is active. */
    {
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        int old_music = arc_mixer_add(&m, dc_src, NULL, ARC_MIX_UNITY_VOLUME);
        arc_sfx_bus_init(&b, &m, old_music);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MUSIC, 5);
        CHECK(arc_sfx_bus_ambient(&b, 3) >= 0);
        CHECK(b.slots[0].frames_left > 0);
        arc_sfx_slot slots[ARC_MIX_MAX_VOICES];
        memcpy(slots, b.slots, sizeof slots);
        int music = arc_mixer_add(&m, dc_src, NULL, 0);
        CHECK(music >= 0 && music != old_music);
        if (music >= 0) {
            arc_sfx_bus_set_music_voice(&b, music, 0);
            CHECK(b.music_voice == music);
            CHECK(m.voices[music].volume == 0);
            CHECK(memcmp(slots, b.slots, sizeof slots) == 0);
            CHECK(b.ambient_last == 3);

            arc_sfx_bus_set_music_voice(&b, music, 1);
            CHECK(b.music_voice == music);
            CHECK(m.voices[music].volume == arc_sfx_bus_gain(&b, ARC_SFX_CAT_MUSIC));
            CHECK(memcmp(slots, b.slots, sizeof slots) == 0);
            CHECK(b.ambient_last == 3);
        }
    }

    /* ---- 6. music-scheme routing: STRICTLY rule-driven (ARC-26) ----------- */
    {
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        /* Default table: exactly the two modelled stand-ins, no mappings —
         * the ARC-15 candidate mapping (0->wilderness, 1->menu) is GONE. */
        CHECK(strcmp(arc_sfx_track_path(&b, 1),
                     "sound\\music\\arcanum.mp3") == 0);
        CHECK(strcmp(arc_sfx_track_path(&b, 2),
                     "sound\\music\\wilderness.mp3") == 0);
        CHECK(arc_sfx_track_path(&b, 3) == NULL);       /* no rule tracks   */
        CHECK(arc_sfx_track_path(&b, 0) == NULL);       /* 0 = none         */
        CHECK(arc_sfx_scheme_track(&b, -1) == 0);       /* absent: no count */
        CHECK(b.scheme_unmapped == 0);
        CHECK(arc_sfx_scheme_track(&b, 0) == 0);        /* former guess 0   */
        CHECK(arc_sfx_scheme_track(&b, 1) == 0);        /* former guess 1   */
        CHECK(arc_sfx_scheme_track(&b, 7) == 0);
        CHECK(b.scheme_unmapped == 3);
        /* Rule table installs real mappings (defaults stay ids 1/2). */
        static const char rules[] =
            "# port rule table (format UNVERIFIED against the original)\n"
            "0|sound\\music\\wastes.mp3\n"
            "1|sound\\music\\arcanum.mp3\n"
            "4|sound\\music\\crypt.mp3\n";
        CHECK(arc_sfx_music_rules_load(&b, rules, sizeof rules - 1) == 3);
        CHECK(arc_sfx_scheme_track(&b, 0) == 3);        /* appended track   */
        CHECK(arc_sfx_scheme_track(&b, 1) == 1);        /* reused default   */
        CHECK(arc_sfx_scheme_track(&b, 4) == 4);
        CHECK(b.scheme_unmapped == 3);                  /* mapped: no count */
        CHECK(arc_sfx_scheme_track(&b, 7) == 0);
        CHECK(b.scheme_unmapped == 4);
        CHECK(strcmp(arc_sfx_track_path(&b, 3),
                     "sound\\music\\wastes.mp3") == 0);
        CHECK(strcmp(arc_sfx_track_path(&b, 4),
                     "sound\\music\\crypt.mp3") == 0);
        /* Malformed buffer: state KEPT (fail-closed, no half table). */
        CHECK(arc_sfx_music_rules_load(&b, "0|x.mp3\nnosep\n", 14) < 0);
        CHECK(arc_sfx_scheme_track(&b, 0) == 3);
        CHECK(arc_sfx_track_path(&b, 4) != NULL);
        /* Absent table (NULL/0): state kept as well. */
        CHECK(arc_sfx_music_rules_load(&b, NULL, 0) < 0);
        CHECK(b.music_rule_count == 3);
    }

    /* ---- 7. ambient scheme fires once per change -------------------------- */
    {
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(arc_sfx_bus_ambient(&b, 3) >= 0);
        CHECK(b.fired[ARC_SFX_AMBIENT] == 1);
        CHECK(arc_sfx_bus_ambient(&b, 3) == 0);         /* same scheme: skip */
        CHECK(b.fired[ARC_SFX_AMBIENT] == 1);
        CHECK(arc_sfx_bus_ambient(&b, 4) >= 0);
        CHECK(b.fired[ARC_SFX_AMBIENT] == 2);
        CHECK(arc_sfx_bus_ambient(&b, -1) == 0);        /* absent: stop      */
        CHECK(b.fired[ARC_SFX_AMBIENT] == 2);
        CHECK(b.ambient_slot == -1 && b.ambient_last == -1);
        CHECK(!arc_mixer_active(&m));
    }

    /* ---- 8. slot pressure: fixed table steals oldest, deterministic ------- */
    {
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        for (int i = 0; i < ARC_MIX_MAX_VOICES + 5; i++) {
            CHECK(arc_sfx_bus_fire(&b, ARC_SFX_ATTACK, 0) >= 0);
        }
        CHECK(b.fired[ARC_SFX_ATTACK] == ARC_MIX_MAX_VOICES + 5);
        /* 21 fires - 15 slots = 6 steals (deterministic: most-decayed, ties
         * by lowest index). */
        CHECK(b.stolen[ARC_SFX_ATTACK] == 6);
    }

    /* ---- 9. VM script sound: bank hit or documented synth fallback -------- */
    {
        static int16_t a[BUF_FRAMES * 2], a2[BUF_FRAMES * 2], c[BUF_FRAMES * 2];
        render_event(a,  ARC_SFX_SCRIPT, 300, ARC_SFX_CAT_SFX, 10);
        render_event(a2, ARC_SFX_SCRIPT, 300, ARC_SFX_CAT_SFX, 10);
        render_event(c,  ARC_SFX_SCRIPT, 301, ARC_SFX_CAT_SFX, 10);
        CHECK(memcmp(a, a2, sizeof a) == 0);            /* same id: identical */
        CHECK(memcmp(a, c, sizeof a) != 0);             /* other id: distinct */
        CHECK(buf_energy(a, BUF_FRAMES) > 0);
        /* The fallback is counted per fire (no bank entry for the id). */
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_SCRIPT, 300) >= 0);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_SCRIPT, 301) >= 0);
        CHECK(b.sample_fallback == 2);
    }

    /* ---- 10. live volume retarget on RUNNING voices (gate round 2) ------- */
    {
        arc_mixer m;
        arc_sfx_bus b;
        int16_t buf[512 * 2];
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_ITEM, 0) >= 0);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MASTER, 0);   /* mute mid-voice */
        arc_mixer_mix(&m, buf, 512);
        CHECK(buf_energy(buf, 512) == 0);            /* running voice muted  */
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MASTER, ARC_SFX_LEVEL_MAX);
        arc_mixer_mix(&m, buf, 512);
        CHECK(buf_energy(buf, 512) > 0);             /* unmute restores it   */
    }

    /* ---- 11. exact-boundary tail: slot reuse stops the stale voice ------- */
    {
        /* A source ending EXACTLY on a mix boundary returns the full frame
         * count, so the mixer keeps its voice active (short/zero return is
         * the end signal). Re-firing must stop that stale voice, or two
         * mixer voices double-pull the reused slot and distort the render
         * (chunked mixing exposes the double-consumption). */
        arc_mixer m;
        arc_sfx_bus b;
        static int16_t y[2400 * 2], ref[2400 * 2];
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_DOOR, 0) >= 0); /* 2400 frames */
        for (int c = 0; c < 3; c++) arc_mixer_mix(&m, y + c * 1600, 800);
        CHECK(buf_energy(y, 2400) > 0);
        CHECK(arc_mixer_active(&m) != 0);     /* exact tail: voice lingers  */
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_DOOR, 0) >= 0); /* slot reuse   */
        arc_mixer m2;
        arc_sfx_bus b2;
        arc_mixer_init(&m2, RATE);
        arc_sfx_bus_init(&b2, &m2, -1);
        CHECK(arc_sfx_bus_fire(&b2, ARC_SFX_DOOR, 0) >= 0);
        for (int c = 0; c < 3; c++) {
            arc_mixer_mix(&m,  y + c * 1600, 800);
            arc_mixer_mix(&m2, ref + c * 1600, 800);
        }
        CHECK(buf_energy(ref, 2400) > 0);
        CHECK(memcmp(y, ref, 2400 * 2 * sizeof(int16_t)) == 0);
    }

    /* ---- 12. attach() resets ambient bookkeeping (gate round 4) ---------- */
    {
        /* A track change rebinds via attach(), discarding all SFX voices —
         * including a sounding ambient. The unchanged scheme index must not
         * suppress the re-fire for a voice that no longer exists. */
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(arc_sfx_bus_ambient(&b, 3) >= 0);
        CHECK(b.fired[ARC_SFX_AMBIENT] == 1);
        arc_sfx_bus_attach(&b, &m, -1);           /* track change wiped all */
        CHECK(b.ambient_slot == -1 && b.ambient_last == -1);
        CHECK(!arc_mixer_active(&m));
        CHECK(arc_sfx_bus_ambient(&b, 3) >= 0);   /* re-fires after the wipe */
        CHECK(b.fired[ARC_SFX_AMBIENT] == 2);
    }

    /* ---- 13. ARC-26 rule parser: strict `key|path` rows ------------------ */
    {
        arc_sfx_rule r[8];
        static const char good[] =
            "# comment\r\n5|sound\\a b.wav\r\n7|sound\\x.mp3\n";
        int n = arc_sfx_rules_parse(good, sizeof good - 1, r, 8);
        CHECK(n == 2);
        CHECK(r[0].key == 5 && strcmp(r[0].path, "sound\\a b.wav") == 0);
        CHECK(r[1].key == 7 && strcmp(r[1].path, "sound\\x.mp3") == 0);
        CHECK(arc_sfx_rules_parse("1|a.wav\n1|b.wav\n", 14, r, 8) < 0);  /* dup */
        CHECK(arc_sfx_rules_parse("1x.wav\n", 7, r, 8) < 0);             /* sep */
        CHECK(arc_sfx_rules_parse("-1|a.wav\n", 9, r, 8) < 0);           /* neg */
        /* ARC-34: keys span the full non-negative i32 range (voice rows
         * are dlg*STRIDE+entry composites); beyond-i32 stays rejected. */
        CHECK(arc_sfx_rules_parse("9999999|a.wav\n", 14, r, 8) == 1);
        CHECK(arc_sfx_rules_parse("3000000000|a.wav\n", 17, r, 8) < 0);
        char long_path[128];
        memset(long_path, 'a', sizeof long_path - 1);
        long_path[sizeof long_path - 1] = '\0';
        char big[192];
        int w = snprintf(big, sizeof big, "1|%s\n", long_path);
        CHECK(arc_sfx_rules_parse(big, (size_t)w, r, 8) < 0);            /* len */
        static const char two[] = "1|a.wav\n2|b.wav\n";
        CHECK(arc_sfx_rules_parse(two, sizeof two - 1, r, 1) < 0);       /* max */
        CHECK(arc_sfx_rules_parse(NULL, 0, r, 8) < 0);                   /* absent */
        char nulbuf[] = "1|a.wav\n";
        CHECK(arc_sfx_rules_parse(nulbuf, 9, r, 8) < 0); /* embedded NUL */
        /* comment-only table parses to zero rules (valid no-op) */
        static const char cmt[] = "# nothing\n";
        CHECK(arc_sfx_rules_parse(cmt, sizeof cmt - 1, r, 8) == 0);
    }

    /* ---- 14. ARC-26 sample bank: VFS WAV -> bank -> verbatim playback ---- */
    {
        static uint8_t wav[64 + 2 * 2 * 512];
        static int16_t ramp[512 * 2];
        for (int f = 0; f < 512; f++) {
            int16_t v = (int16_t)((f * 37) % 2001 - 1000);
            ramp[2 * f] = v;
            ramp[2 * f + 1] = (int16_t)(-v);
        }
        size_t len = build_wav(wav, sizeof wav, RATE, 2, ramp, 512);
        CHECK(len == 44 + 512 * 4);
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(arc_sfx_sample_store(&b, 300, wav, len) == 0);
        CHECK(b.sample_count == 1 && b.sample[0].id == 300);
        CHECK(b.sample[0].frames == 512);
        /* Bank hit plays the sample VERBATIM at unity gain (level 10*10):
         * single voice, Q8.8 unity, no clipping for these amplitudes. */
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_SCRIPT, 300) >= 0);
        CHECK(b.sample_fallback == 0);
        static int16_t out[BUF_FRAMES * 2];
        arc_mixer_mix(&m, out, 600);
        CHECK(memcmp(out, ramp, 512 * 2 * sizeof(int16_t)) == 0);
        /* Unknown id -> documented synth fallback (counted, distinct). */
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_SCRIPT, 4242) >= 0);
        CHECK(b.sample_fallback == 1);
        arc_mixer_mix(&m, out, 600);
        CHECK(memcmp(out, ramp, 512 * 2 * sizeof(int16_t)) != 0);
        /* Mono 22050 Hz input: load-time resample to the mixer rate. */
        static int16_t mono[256];
        for (int f = 0; f < 256; f++) mono[f] = (int16_t)((f * 31) % 1000);
        len = build_wav(wav, sizeof wav, 22050, 1, mono, 256);
        CHECK(len > 0);
        CHECK(arc_sfx_sample_store(&b, 7, wav, len) == 0);
        CHECK(b.sample[1].frames >= 480 && b.sample[1].frames <= 540);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_SCRIPT, 7) >= 0);
        arc_mixer_mix(&m, out, 600);
        CHECK(buf_energy(out, 600) > 0);
        /* Same id replaces the entry (bank stays bounded). */
        CHECK(arc_sfx_sample_store(&b, 7, wav, len) == 0);
        CHECK(b.sample_count == 2);
        /* Undecodable inputs are rejected fail-closed (synth stays): build
         * a valid small WAV first, THEN mutate single header fields. */
        size_t blen = build_wav(wav, sizeof wav, RATE, 2, ramp, 8);
        CHECK(blen > 0);
        CHECK(arc_sfx_sample_store(&b, 8, wav, 10) < 0);          /* short */
        wav[34] = 8;                                              /* bits  */
        CHECK(arc_sfx_sample_store(&b, 8, wav, blen) < 0);
        wav[34] = 16;
        wav[20] = 85;                                             /* fmt   */
        CHECK(arc_sfx_sample_store(&b, 8, wav, blen) < 0);
        wav[20] = 1;
        CHECK(arc_sfx_sample_store(&b, 8, wav, blen - 4) < 0);    /* trunc */
        CHECK(b.sample_count == 2);
        CHECK(arc_sfx_sample_store(&b, 8, NULL, 0) < 0);
        /* Bank capacity: 16 distinct ids, the 17th is rejected. */
        arc_mixer m3;
        arc_sfx_bus b3;
        arc_mixer_init(&m3, RATE);
        arc_sfx_bus_init(&b3, &m3, -1);
        size_t small = build_wav(wav, sizeof wav, RATE, 2, ramp, 8);
        for (int i = 0; i < ARC_SFX_SAMPLE_MAX; i++) {
            CHECK(arc_sfx_sample_store(&b3, 1000 + i, wav, small) == 0);
        }
        CHECK(b3.sample_count == ARC_SFX_SAMPLE_MAX);
        CHECK(arc_sfx_sample_store(&b3, 2000, wav, small) < 0);
        arc_sfx_bus_samples_clear(&b3);
        CHECK(b3.sample_count == 0 && b3.bank_frames == 0);
        arc_sfx_bus_samples_clear(&b3);                    /* idempotent */
        arc_sfx_bus_samples_clear(&b);   /* LSan: section bus frees its bank */
    }

    /* ---- 15. ARC-26 voice line: one-shot sample, silent without ---------- */
    {
        static uint8_t wav[64 + 2 * 2 * 512];
        static int16_t line[400 * 2], other[16 * 2];
        for (int f = 0; f < 400; f++) {
            line[2 * f] = (int16_t)((f * 7) % 997 - 498);
            line[2 * f + 1] = (int16_t)(((f * 11) % 997) - 498);
        }
        for (int f = 0; f < 16; f++) other[2 * f] = other[2 * f + 1] = 1234;
        size_t llen = build_wav(wav, sizeof wav, RATE, 2, line, 400);
        size_t olen = build_wav(wav + llen, sizeof wav - llen, RATE, 2,
                                other, 16);
        CHECK(llen > 0 && olen > 0);
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        /* Without a line: silent (section 4 re-checked the counters). */
        CHECK(arc_sfx_voice_load(&b, wav, llen) == 0);
        CHECK(b.voice_line.frames == 400);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_VOICE, 12) >= 0);
        CHECK(b.voice_miss == 0);
        /* A SOUNDING line is not replaced (old audio keeps playing). */
        CHECK(arc_sfx_voice_load(&b, wav + llen, olen) == -1);
        CHECK(b.voice_line.frames == 400);
        static int16_t out[BUF_FRAMES * 2];
        arc_mixer_mix(&m, out, 500);
        CHECK(memcmp(out, line, 400 * 2 * sizeof(int16_t)) == 0);
        /* After the line ended, a new one loads and plays. */
        CHECK(arc_sfx_voice_load(&b, wav + llen, olen) == 0);
        CHECK(b.voice_line.frames == 16);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_VOICE, 13) >= 0);
        arc_mixer_mix(&m, out, 64);
        CHECK(memcmp(out, other, 16 * 2 * sizeof(int16_t)) == 0);
        /* Category gain applies to the sample like to synth voices. */
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_VOICE, 0);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_VOICE, 14) >= 0);
        arc_mixer_mix(&m, out, 64);
        CHECK(buf_energy(out, 64) == 0);
        arc_sfx_bus_samples_clear(&b);
        CHECK(b.voice_line.pcm == NULL);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_VOICE, 15) == -1); /* silent */
        CHECK(b.voice_miss == 1);
    }

    /* ---- 17. ARC-34: per-dialog voice keys + bank-hit confirmation ----- */
    {
        /* Voice composite: entry nums are only unique WITHIN a dialogue —
         * dlg 0 keeps the bare entry, the SAME entry in different dialogs
         * is DISTINCT (the audit-#13 same-recording collision), bounds
         * fail closed (0 = unmapped). */
        int32_t k = 0;
        CHECK(arc_sfx_voice_key(0, 5, &k) == 1 && k == 5);
        CHECK(arc_sfx_voice_key(1, 5, &k) == 1 &&
              k == ARC_SFX_VOICE_STRIDE + 5);
        CHECK(arc_sfx_voice_key(2, 5, &k) == 1 &&
              k == 2 * ARC_SFX_VOICE_STRIDE + 5);
        CHECK(k != 5);                                  /* not dlg 0's rec */
        CHECK(arc_sfx_voice_key(21474, 83647, &k) == 1);/* i32 ceiling     */
        CHECK(k == 2147483647);
        CHECK(arc_sfx_voice_key(21474, 83648, &k) == 0);/* one past        */
        CHECK(arc_sfx_voice_key(21475, 0, &k) == 0);
        CHECK(arc_sfx_voice_key(2, ARC_SFX_VOICE_STRIDE, &k) == 0);
        CHECK(arc_sfx_voice_key(2, ARC_SFX_VOICE_STRIDE - 1, &k) == 1);
        CHECK(arc_sfx_voice_key(-1, 5, &k) == 0);
        CHECK(arc_sfx_voice_key(1, -5, &k) == 0);
        CHECK(arc_sfx_voice_key(1, 5, NULL) == 0);
        /* One voice table carries the SAME entry number for TWO dialogs
         * (composite keys differ; the bare-entry model saw a duplicate
         * key and rejected the whole buffer). */
        arc_sfx_rule vr[8];
        static const char two_dlgs[] =
            "100005|sound\\d1.wav\n200005|sound\\d2.wav\n";
        int vn = arc_sfx_rules_parse(two_dlgs, sizeof two_dlgs - 1, vr, 8);
        CHECK(vn == 2);
        if (vn == 2) {
            CHECK(arc_sfx_voice_key(1, 5, &k) == 1 && vr[0].key == k);
            CHECK(arc_sfx_voice_key(2, 5, &k) == 1 && vr[1].key == k);
            CHECK(vr[0].key != vr[1].key);
        }
        /* Host-hook confirmation contract (game_vm_act_play_sound): the
         * sample_fallback delta around a fire distinguishes a real bank
         * hit (original sample PLAYED -> action confirms, return 1) from
         * the synth stand-in (unverified census, return 0). */
        static uint8_t wav[64 + 2 * 2 * 64];
        static int16_t tone[64 * 2];
        for (int f = 0; f < 64; f++) tone[2*f] = tone[2*f+1] = 300;
        size_t wlen = build_wav(wav, sizeof wav, RATE, 2, tone, 64);
        CHECK(wlen > 0);
        arc_mixer m;
        arc_sfx_bus b;
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(arc_sfx_sample_store(&b, 300, wav, wlen) == 0);
        uint32_t before = b.sample_fallback;
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_SCRIPT, 300) >= 0);
        CHECK(b.sample_fallback == before);             /* bank hit: played */
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_SCRIPT, 301) >= 0);
        CHECK(b.sample_fallback == before + 1);         /* stand-in: census */

        /* ARC-39: voice interrupt stops active voice slot immediately */
        CHECK(arc_sfx_voice_load(&b, wav, wlen) == 0);
        int v_idx = arc_sfx_bus_fire(&b, ARC_SFX_VOICE, 0);
        CHECK(v_idx >= 0);
        CHECK(arc_sfx_voice_load(&b, wav, wlen) != 0);  /* busy while active */
        arc_sfx_voice_stop(&b);
        CHECK(arc_sfx_voice_load(&b, wav, wlen) == 0);  /* next line loads  */

        arc_sfx_bus_samples_clear(&b);                  /* LSan: free bank  */
    }

    /* Footsteps use distinct surface synths and prefer a bank sample. */
    {
        static const int durations[] = { 280, 190, 240, 340 };
        static const int amplitudes[] = {
            ARC_SFX_AMP / 3, ARC_SFX_AMP / 2, ARC_SFX_AMP * 2 / 5,
            ARC_SFX_AMP / 3
        };
        arc_mixer m;
        arc_sfx_bus b;
        int16_t out[512 * 2];
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        for (int surface = 0; surface < 4; surface++) {
            CHECK(arc_sfx_bus_fire(&b, ARC_SFX_FOOTSTEP, surface) >= 0);
            CHECK(b.fired[ARC_SFX_FOOTSTEP] == (uint32_t)(surface + 1));
            CHECK(b.slots[0].frames_total == durations[surface]);
            arc_mixer_mix(&m, out, 512);
            CHECK(buf_peak(out, 512) == amplitudes[surface]);
            CHECK(!arc_mixer_active(&m));
        }
        static const int16_t pcm[] = { 321, -321, 654, -654 };
        uint8_t wav[44 + sizeof pcm];
        size_t len = build_wav(wav, sizeof wav, RATE, 2, pcm, 2);
        CHECK(arc_sfx_sample_store(&b, 901, wav, len) == 0);
        CHECK(arc_sfx_bus_fire(&b, ARC_SFX_FOOTSTEP, 5) >= 0);
        arc_mixer_mix(&m, out, 512);
        CHECK(memcmp(out, pcm, sizeof pcm) == 0);
        CHECK(b.fired[ARC_SFX_FOOTSTEP] == 5);
        arc_sfx_bus_samples_clear(&b);
    }

    /* Ambient wraps continuously, shares the live SFX gain and owns one slot. */
    {
        arc_mixer m;
        arc_sfx_bus b;
        int16_t out[512 * 2];
        arc_mixer_init(&m, RATE);
        arc_sfx_bus_init(&b, &m, -1);
        CHECK(b.ambient_slot == -1);
        CHECK(arc_sfx_bus_ambient(&b, 1) >= 0);
        int slot = b.ambient_slot;
        for (int i = 0; i < RATE / 512 + 2; i++) {
            arc_mixer_mix(&m, out, 512);
            int32_t peak = buf_peak(out, 512);
            CHECK(peak > 0 && peak <= ARC_SFX_AMP / 12);
        }
        CHECK(arc_sfx_bus_ambient(&b, 2) >= 0);
        CHECK(b.ambient_slot == slot);
        int active = 0;
        for (int i = 0; i < ARC_MIX_MAX_VOICES; i++) active += m.voices[i].active;
        CHECK(active == 1);
        CHECK(b.fired[ARC_SFX_AMBIENT] == 2 && b.stolen[ARC_SFX_AMBIENT] == 0);

        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_SFX, 0);
        arc_mixer_mix(&m, out, 512);
        CHECK(buf_peak(out, 512) == 0);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_SFX, ARC_SFX_LEVEL_MAX);
        arc_mixer_mix(&m, out, 512);
        CHECK(buf_peak(out, 512) > 0);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MASTER, 0);
        arc_mixer_mix(&m, out, 512);
        CHECK(buf_peak(out, 512) == 0);
        arc_sfx_bus_set_level(&b, ARC_SFX_CAT_MASTER, ARC_SFX_LEVEL_MAX);
        arc_sfx_bus_ambient_stop(&b);
        CHECK(b.ambient_slot == -1 && b.ambient_last == -1);
        CHECK(!arc_mixer_active(&m));
        arc_mixer_mix(&m, out, 512);
        CHECK(buf_peak(out, 512) == 0);

        CHECK(arc_sfx_bus_ambient(&b, 2) >= 0);
        /* Drive the loop near its wrap, where it has fewer frames left
         * than the one-shots and would otherwise be chosen for stealing. */
        for (int i = 0; i < RATE / 512; i++) arc_mixer_mix(&m, out, 512);
        for (int i = 0; i < ARC_MIX_MAX_VOICES; i++)
            CHECK(arc_sfx_bus_fire(&b, ARC_SFX_ATTACK, 0) >= 0);
        CHECK(b.stolen[ARC_SFX_ATTACK] == 2);
        arc_mixer_mix(&m, out, 512);
        CHECK(b.ambient_slot == slot);
        if (b.ambient_slot >= 0) {
            CHECK(b.slots[b.ambient_slot].loop == 1);
            CHECK(b.slots[b.ambient_slot].frames_left > RATE - 512);
        }
    }

    if (fail_count == 0) printf("sfx_bus: all checks passed\n");
    return fail_count == 0 ? 0 : 1;
}
