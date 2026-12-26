/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-15 (audit #13): gameplay SFX + map sound-scheme routing onto the B-012
 * software mixer. ARC-26 (audit #13 rest): real audio DATA SOURCES via VFS
 * rule tables, fail-closed onto the ARC-15 stand-ins.
 *
 * ARC-15 modelled the routing: a fixed event table (ARC_SFX_EVENT_COUNT)
 * with per-event synth parameters (deterministic integer one-shots and
 * a continuous ambient bed), category volumes (master/music/sfx/voice) as integer
 * slider levels 0..ARC_SFX_LEVEL_MAX mapped to Q8.8 gains (the 0..10 scale
 * is a port-side convention — the original is UNVERIFIED), live music voice
 * gain retargeting, and per-sector sound-scheme helpers (SEC 0xAA0003).
 *
 * ARC-26 replaces the GUESSED data with rule-driven sourcing (style of the
 * ARC-21/22 rule loaders: VFS-first, whole-buffer-or-nothing parse, every
 * failure keeps the documented stand-in):
 *   - MUSIC: track ids resolve through a track table. Defaults are the two
 *     modelled stand-ins (1=menu, 2=wilderness); a port-authored rule file
 *     `rules\music.mes` (`scheme|path` lines — the original sound-scheme
 *     table is not in the repo, format UNVERIFIED) appends tracks and
 *     installs the scheme->track mapping. arc_sfx_scheme_track maps
 *     STRICTLY through that table: the ARC-15 candidate mapping for
 *     schemes 0/1 was guesswork and is REMOVED — unmapped schemes keep the
 *     current track and are counted.
 *   - SFX: `rules\sounds.mes` (`sound_id|path`) keys the VM play-sound id
 *     space to VFS WAV samples (PCM S16LE mono/stereo, 8..96 kHz,
 *     load-time resampled by the integer core resampler). Samples are
 *     pre-decoded into a bounded bank — the fire path stays allocation
 *     free. A bank hit plays the sample verbatim; unknown ids keep the
 *     documented synth stand-in (counted in sample_fallback).
 *   - VOICE: `rules\voice.mes` (`dlg_entry_num|path`) maps dialogue lines
 *     to one-shot voice samples (arc_sfx_voice_load + ARC_SFX_VOICE fire).
 *     Without a stored line the category is SILENT (voice_miss) — the
 *     ARC-15 VOICE synth stand-in is removed (audit #13).
 *
 * Design rules (R11/D-025/D-026/D-033): integer only, zero heap on the fire
 * path (all decoding/loading happens at rule-load time), fixed slot table
 * (no allocation per fire), no game data compiled in — every audio byte is
 * read from the user's VFS at runtime and no path is ever printed. */
#ifndef ARCPORT_SFX_BUS_H
#define ARCPORT_SFX_BUS_H
#include <stddef.h>
#include <stdint.h>
#include "core/audio_mix.h"

/* Gameplay SFX events (audit #13). Distinct synth signature per event. */
typedef enum {
    ARC_SFX_ATTACK = 0,   /* PC swing (combat loop)                        */
    ARC_SFX_HIT,          /* landed blow (damage dealt > 0)                */
    ARC_SFX_DOOR,         /* portal/door opened                            */
    ARC_SFX_ITEM,         /* item taken into the pack                      */
    ARC_SFX_LEVELUP,      /* XP crossed a level threshold                  */
    ARC_SFX_UI,           /* UI screen transition                          */
    ARC_SFX_VOICE,        /* dialogue voice (VFS sample, else SILENT)      */
    ARC_SFX_AMBIENT,      /* sector ambient_scheme change                  */
    ARC_SFX_SCRIPT,       /* .scr VM play-sound (variant=sound id)         */
    ARC_SFX_FOOTSTEP,     /* movement sound (variant selects surface)      */
    ARC_SFX_EVENT_COUNT
} arc_sfx_event;

/* Volume categories. MASTER scales everything, MUSIC retargets the music
 * voice, SFX covers gameplay events, VOICE the dialogue category. */
typedef enum {
    ARC_SFX_CAT_MASTER = 0,
    ARC_SFX_CAT_MUSIC,
    ARC_SFX_CAT_SFX,
    ARC_SFX_CAT_VOICE,
    ARC_SFX_CAT_COUNT
} arc_sfx_cat;

/* Slider scale 0..10 (port convention, see header comment). The handheld
 * ships music/voice/effects = 5 (settings-inventory.md). */
#define ARC_SFX_LEVEL_MAX 10

/* Synth start amplitude (pre-envelope, pre-gain); far below INT16_MAX so a
 * full voice table at max gain cannot overflow the mixer accumulator. */
#define ARC_SFX_AMP 9000

/* Track table: the two modelled stand-ins (ids 1=menu, 2=wilderness) plus
 * rule-installed tracks from `rules\music.mes` (ids 3..). */
#define ARC_SFX_TRACK_MAX       24
#define ARC_SFX_TRACK_PATH_MAX  96

/* Rule files (`key|path` lines, `#` comments): music scheme indices, VM
 * sound ids, dialogue entry nums all share one strict parser. */
#define ARC_SFX_RULES_TEXT_MAX  8192
#define ARC_SFX_RULES_MAX       32

/* Sample bank: pre-decoded VFS WAVs, interleaved stereo S16 at the bus
 * mixer rate. Caps are port-authored R11 budgets (single sample 4 s, whole
 * bank 6 s @ 44.1 kHz stereo); oversized or over-budget loads are rejected
 * fail-closed (the synth stand-in stays). */
#define ARC_SFX_SAMPLE_MAX        16
#define ARC_SFX_SAMPLE_FRAMES_MAX (44100 * 4)
#define ARC_SFX_BANK_FRAMES_MAX   (44100 * 6)

/* One `key|path` rule row (music scheme / VM sound id / voice line — the
 * voice key is the per-dialog ARC-34 composite, see arc_sfx_voice_key). */
typedef struct {
    int32_t key;
    char    path[ARC_SFX_TRACK_PATH_MAX];
} arc_sfx_rule;

/* A pre-decoded VFS sample: interleaved stereo S16 at the bus mixer rate. */
typedef struct {
    int32_t  id;      /* bank key; 1 marks the separate voice line */
    int32_t  frames;  /* stereo frames in pcm (0 = empty)              */
    int16_t *pcm;     /* malloc'd, owned by the bus                    */
} arc_sfx_sample;

typedef struct {
    uint32_t phase;        /* 32-bit oscillator phase accumulator         */
    uint32_t phase_inc;    /* per-frame increment = hz*2^32/rate          */
    int32_t  amp;          /* start amplitude (pre-envelope, pre-gain)    */
    int      frames_left;  /* remaining frames (0 = slot free)            */
    int      frames_total; /* envelope divisor / sample total             */
    int      voice;        /* mixer voice index, -1 when not attached     */
    uint8_t  cat;          /* category fired under (live gain retargets)  */
    uint8_t  loop;         /* 0 = one-shot, 1 = continuous ambient bed      */
    const arc_sfx_sample *samp; /* active VFS sample (NULL = synth)       */
    int      samp_pos;     /* sample frame cursor                         */
} arc_sfx_slot;

typedef struct {
    arc_mixer *mix;                          /* borrowed, never owned     */
    int        music_voice;                  /* mixer idx, -1 = none      */
    int32_t    level[ARC_SFX_CAT_COUNT];     /* 0..ARC_SFX_LEVEL_MAX      */
    arc_sfx_slot slots[ARC_MIX_MAX_VOICES];  /* host voice 0 excluded via */
                                              /* capacity, see .c         */
    uint32_t   fired[ARC_SFX_EVENT_COUNT];   /* census: fires per event   */
    uint32_t   stolen[ARC_SFX_EVENT_COUNT];  /* census: slot steals       */
    uint32_t   scheme_unmapped;              /* music schemes w/o rule    */
    int32_t    ambient_last;                 /* last ambient_scheme_idx   */
    int        ambient_slot;                 /* slots[] index, -1 = none  */
    /* ---- ARC-26: VFS data sourcing (all fail-closed, see header) ------ */
    char       track_path[ARC_SFX_TRACK_MAX][ARC_SFX_TRACK_PATH_MAX];
    int        track_count;                  /* >=2 after init (1/2)      */
    struct { int32_t scheme; int track; } music_rule[ARC_SFX_RULES_MAX];
    int        music_rule_count;
    arc_sfx_sample sample[ARC_SFX_SAMPLE_MAX]; /* SFX sample bank         */
    int        sample_count;                 /* bank fill level           */
    int32_t    bank_frames;                  /* R11 budget bookkeeping    */
    arc_sfx_sample voice_line;               /* one-shot dialogue voice   */
    uint32_t   sample_fallback;              /* SCRIPT fires w/o bank hit */
    uint32_t   voice_miss;                   /* VOICE fires w/o line      */
} arc_sfx_bus;

/* Initialise the bus on `m`. `music_voice` is the mixer index of the music
 * stream (-1 when none); its gain is retargeted to the MUSIC category level.
 * Levels start at ARC_SFX_LEVEL_MAX for every category; the track table
 * starts as the two modelled stand-ins (ids 1/2) with no scheme mappings. */
void  arc_sfx_bus_init(arc_sfx_bus *b, arc_mixer *m, int music_voice);

/* (Re-)attach after the host re-initialised the mixer (game_set_music_track
 * reinits the mixer on track change): drops all SFX slots, rebinds the music
 * voice and re-applies its category gain. Levels/census/rules/bank are
 * preserved (the bank outlives mixer reinits). */
void  arc_sfx_bus_attach(arc_sfx_bus *b, arc_mixer *m, int music_voice);

/* Rebind the music voice on the current mixer, preserving SFX slots and
 * ambient tracking. A nonzero `apply_gain` applies the MUSIC level. */
void  arc_sfx_bus_set_music_voice(arc_sfx_bus *b, int music_voice, int apply_gain);

/* Set a category slider level (clamped to 0..ARC_SFX_LEVEL_MAX) and
 * retarget the gains of active voices immediately. */
void  arc_sfx_bus_set_level(arc_sfx_bus *b, arc_sfx_cat cat, int level);

/* Effective Q8.8 gain of a category (cat level * master), for tests/UI. */
int32_t arc_sfx_bus_gain(const arc_sfx_bus *b, arc_sfx_cat cat);

/* Fire `ev` (variant: VM sound id, footstep surface, or ambient scheme).
 * ARC-26: a bank hit under `variant` plays the VFS sample verbatim;
 * ARC_SFX_SCRIPT without a bank hit plays the documented synth stand-in
 * (counted in sample_fallback); ARC_SFX_VOICE plays the stored voice line
 * or is SILENT (voice_miss). Footsteps use bank key 900 + (variant & 3)
 * or a surface-specific synth. Ambient replaces its existing loop.
 * A full table steals the most decayed non-ambient slot (counted in
 * `stolen`). Returns the mixer voice index or -1 on failure. Never allocates. */
int   arc_sfx_bus_fire(arc_sfx_bus *b, arc_sfx_event ev, int32_t variant);

/* Sector music_scheme_idx (SEC 0xAA0003) -> track id, STRICTLY through the
 * rule table installed by arc_sfx_music_rules_load (the ARC-15 candidate
 * mapping for schemes 0/1 was guesswork and is REMOVED). Fail-closed: -1
 * (absent) or unmapped indices return 0 = keep the current track (unmapped
 * counted in `scheme_unmapped`). */
int   arc_sfx_scheme_track(arc_sfx_bus *b, int32_t music_scheme_idx);

/* Replace the ambient loop when the scheme changes. A negative scheme
 * stops it. Returns the fire result, 0 when nothing fired. */
int   arc_sfx_bus_ambient(arc_sfx_bus *b, int32_t ambient_scheme_idx);

/* Stop the ambient loop and reset its scheme tracking. */
void arc_sfx_bus_ambient_stop(arc_sfx_bus *b);

/* Parse a `key|path` rule text (`#` comments, CRLF tolerated, duplicate and
 * out-of-range keys rejected, paths 1..ARC_SFX_TRACK_PATH_MAX-1 printable
 * chars). Returns the rule count >= 0, or -1 on any malformed input —
 * nothing is then written (whole-buffer-or-nothing). */
int   arc_sfx_rules_parse(const char *buf, size_t len, arc_sfx_rule *out,
                          int max);

/* ARC-34: voice entries per dialogue addressed by the caller — entry
 * numbers are only unique WITHIN a dialogue, so the VOICE rule key is the
 * composite dlg_num * ARC_SFX_VOICE_STRIDE + entry_num (dlg_num 0 keeps
 * the bare entry number). Pairs outside the representable range (entry
 * >= STRIDE, dlg overflow) return 0: unmapped / fail-closed silence. */
#define ARC_SFX_VOICE_STRIDE 100000
int   arc_sfx_voice_key(int32_t dlg_num, int32_t entry_num,
                        int32_t *key_out);

/* Install the music rule table (ARC-26). Fail-closed whole-buffer parse: on
 * any error the previous state is kept; on success the track table is reset
 * to the modelled defaults first, then rule tracks are appended (ids 3..,
 * existing paths reused) and the scheme->track mappings installed. Returns
 * the mapping count or -1 (state untouched). */
int   arc_sfx_music_rules_load(arc_sfx_bus *b, const char *buf, size_t len);

/* Track id -> VFS path (1-based into the bus track table), NULL when the
 * id is unknown (the caller fails closed: silence / keep current track). */
const char *arc_sfx_track_path(const arc_sfx_bus *b, int track_id);

/* Decode a VFS WAV (PCM S16LE, mono/stereo, 8..96 kHz) into the bank under
 * `id` (load-time resample to the mixer rate; truncates at the documented
 * frame caps). Returns 0 stored, -1 rejected (undecodable / over budget /
 * entry in use) — the caller keeps the synth stand-in. */
int   arc_sfx_sample_store(arc_sfx_bus *b, int32_t id, const void *wav_buf,
                           size_t len);

/* Decode a one-shot dialogue voice line (same WAV contract). Returns 0
 * stored, -1 rejected (a line still sounding is kept, not replaced). */
int   arc_sfx_voice_load(arc_sfx_bus *b, const void *wav_buf, size_t len);

/* Stop any actively playing dialogue voice slot immediately so a newly
 * selected dialogue line can interrupt the previous line cleanly. */
void  arc_sfx_voice_stop(arc_sfx_bus *b);

/* Release every bank sample + the voice line (idempotent, NULL-pcm safe). */
void  arc_sfx_bus_samples_clear(arc_sfx_bus *b);

#endif
