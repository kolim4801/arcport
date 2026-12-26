/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Live decoded-ART resource cache — see artres.h for the contract. */
#include "art/artres.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/art.h"
#include "fmt/fmt.h"

/* Cap on decoded pixels per frame (RLE can expand well past the on-disk blob,
 * so a tiny malformed file could otherwise claim a huge sprite). 16 Mpx = a
 * 64 MB ARGB blob — far above any real sprite, so a corrupt header can't force
 * an unbounded allocation. Over-cap frames fail to decode (a load_fail). */
#define ARC_ARTRES_MAX_PIXELS (16u * 1024u * 1024u)

/* Max distinct frames one visible-set pass may pin at once. A pass that needs
 * more returns NULL for the overflow use() (counted as a reject). Generous for
 * the harness/scene; raising it for a dense real map is on-device tuning
 * (B-058). Fixed-size so a pass does no heap work. */
#define ARC_ARTRES_MAX_VISIBLE 512u

/* Decoded frame blob: header + ARGB pixels + two h-entry row-bound arrays,
 * one allocation accounted in full by the cache and freed with plain free(). */
typedef struct {
    uint32_t w, h;
    uint16_t *row_x0, *row_x1;
    uint8_t has_partial_alpha;
    uint8_t spans_solid;
    uint32_t argb[]; /* w*h pixels */
} art_blob;

/* Cached parsed ART metadata per ART resource (B-058): header, pre-parsed
 * frame-header table, precomputed pixel-blob offsets, and pre-converted
 * ARGB8888 palette. Kept in an open-addressing table keyed by (path_id, path)
 * so frame draws and re-decodes never reparse the .art header or re-walk the
 * frame table. */
typedef struct parsed_art {
    uint64_t       id;
    char          *path;
    arc_art        art;       /* art.buf is NULL once raw buffer is released */
    arc_art_frame *frames;    /* [art.hdr.frames] */
    size_t        *blob_offs; /* [art.hdr.frames] */
    uint32_t       pals[4][256];
    uint8_t        pal_ok[4];
    int            default_slot;
    int            used;
} parsed_art;

#define PARSED_INIT_CAP 32u
#define RAW_MAX_ENTRIES 24u
#define RAW_MAX_BYTES (8u * 1024u * 1024u)
#define RAW_MAX_FILE_BYTES (4u * 1024u * 1024u)

typedef struct {
    uint64_t id;
    char *path;
    void *data;
    size_t len;
} raw_art;

struct arc_artres {
    arc_map_source src;
    arc_cache     *cache;      /* owned if owns_cache != 0, else borrowed */
    int            owns_cache;
    int            palette_slot;

    /* Per-ART-resource parsed header + frame table cache. */
    parsed_art    *parsed_tab;
    size_t         parsed_cap;
    size_t         parsed_cnt;
    uint64_t       parse_count;

    /* Inflated files, most recently used first; independent of decoded pins. */
    raw_art        raw_lru[RAW_MAX_ENTRIES];
    size_t         raw_count;
    size_t         raw_bytes;

    /* Per-pass pin list (arrivals acquired this pass, released at view_end). */
    arc_cache_entry *pinned[ARC_ARTRES_MAX_VISIBLE];
    arc_cache_key    pinned_keys[ARC_ARTRES_MAX_VISIBLE];
    uint16_t         pin_ht[1024];
    uint32_t         pin_ht_epoch[1024];
    uint32_t         pin_epoch;
    uint64_t         pass_rejects;
    size_t           npinned;
    int              in_pass;

    /* Transient context for the loader: the path of the frame being acquired.
     * Valid only across one arc_cache_acquire_tagged() (single-threaded). */
    const char *pending_path;
};

/* FNV-1a 64 of the backslash-keyed path -> the cache id (artcache.h: "resolved
 * VFS path id/hash"). A 64-bit collision across two distinct paths would alias
 * their frames — astronomically unlikely and inherent to the hashed-id design. */
static uint64_t path_id(const char *p)
{
    uint64_t h = 1469598103934665603ULL; /* FNV offset basis */
    for (; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ULL; }
    return h;
}

static void raw_evict(arc_artres *ar)
{
    raw_art *entry = &ar->raw_lru[--ar->raw_count];
    ar->raw_bytes -= entry->len;
    free(entry->path);
    free(entry->data);
    memset(entry, 0, sizeof *entry);
}

static void raw_clear(arc_artres *ar)
{
    while (ar->raw_count) { raw_evict(ar); }
}

/* Cached data is borrowed until the next raw_read/clear. Only *owned needs
 * freeing by the caller when retention is disabled or its path allocation fails. */
static int raw_read(arc_artres *ar, uint64_t id, const char *path,
                     void **raw, size_t *rawlen, void **owned)
{
    *raw = NULL;
    *rawlen = 0;
    *owned = NULL;
    for (size_t i = 0; i < ar->raw_count; i++) {
        raw_art entry = ar->raw_lru[i];
        if (entry.id != id || strcmp(entry.path, path) != 0) { continue; }
        memmove(ar->raw_lru + 1, ar->raw_lru, i * sizeof entry);
        ar->raw_lru[0] = entry;
        *raw = entry.data;
        *rawlen = entry.len;
        return 0;
    }
    if (!ar->src.read ||
        ar->src.read(ar->src.ctx, path, raw, rawlen) != 0 || !*raw) {
        free(*raw);
        *raw = NULL;
        return -1;
    }
    *owned = *raw;
    if (*rawlen > RAW_MAX_FILE_BYTES) { return 0; }
    size_t path_len = strlen(path) + 1;
    char *path_copy = malloc(path_len);
    if (!path_copy) { return 0; }
    memcpy(path_copy, path, path_len);
    while (ar->raw_count >= RAW_MAX_ENTRIES ||
           *rawlen > RAW_MAX_BYTES - ar->raw_bytes) {
        raw_evict(ar);
    }
    memmove(ar->raw_lru + 1, ar->raw_lru,
            ar->raw_count * sizeof ar->raw_lru[0]);
    ar->raw_lru[0] = (raw_art){id, path_copy, *raw, *rawlen};
    ar->raw_count++;
    ar->raw_bytes += *rawlen;
    *owned = NULL;
    return 0;
}

/* Choose the palette slot to decode with: the requested one if present, else
 * the first present slot. Returns the slot, or -1 when the ART has no palette. */
static int pick_palette(const arc_art *a, int want)
{
    if (want >= 0 && want < 4 && a->palette_present[want]) { return want; }
    for (int s = 0; s < 4; s++) { if (a->palette_present[s]) { return s; } }
    return -1;
}

static void parsed_entry_free(parsed_art *pa)
{
    if (!pa || !pa->used) { return; }
    free(pa->path);
    free(pa->frames);
    free(pa->blob_offs);
    memset(pa, 0, sizeof *pa);
}

static void parsed_clear(arc_artres *ar)
{
    if (!ar || !ar->parsed_tab) { return; }
    for (size_t i = 0; i < ar->parsed_cap; i++) {
        parsed_entry_free(&ar->parsed_tab[i]);
    }
    ar->parsed_cnt = 0;
}

static const parsed_art *parsed_find(const arc_artres *ar, uint64_t id,
                                     const char *path)
{
    if (!ar || !ar->parsed_tab || ar->parsed_cap == 0 || !path) { return NULL; }
    size_t mask = ar->parsed_cap - 1;
    for (size_t i = (size_t)id & mask; ar->parsed_tab[i].used; i = (i + 1) & mask) {
        if (ar->parsed_tab[i].id == id &&
            strcmp(ar->parsed_tab[i].path, path) == 0) {
            return &ar->parsed_tab[i];
        }
    }
    return NULL;
}

static int parsed_grow(arc_artres *ar)
{
    size_t new_cap = ar->parsed_cap ? ar->parsed_cap * 2 : PARSED_INIT_CAP;
    parsed_art *ntab = (parsed_art *)calloc(new_cap, sizeof *ntab);
    if (!ntab) { return -1; }
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < ar->parsed_cap; i++) {
        if (!ar->parsed_tab[i].used) { continue; }
        size_t slot = (size_t)ar->parsed_tab[i].id & mask;
        while (ntab[slot].used) { slot = (slot + 1) & mask; }
        ntab[slot] = ar->parsed_tab[i];
    }
    free(ar->parsed_tab);
    ar->parsed_tab = ntab;
    ar->parsed_cap = new_cap;
    return 0;
}

/* Build a parsed_art from an already-read raw .art buffer. Does not insert into
 * `ar` yet so a subsequent frame-decode error leaves nothing cached as OK. */
static int parsed_build(const arc_artres *ar, uint64_t id, const char *path,
                        const uint8_t *raw, size_t rawlen, parsed_art *out)
{
    memset(out, 0, sizeof *out);
    arc_art a;
    if (arc_art_open(raw, rawlen, &a) != ARC_FMT_OK) { return -1; }
    int slot = pick_palette(&a, ar->palette_slot);
    if (slot < 0) { return -1; }
    out->default_slot = slot;
    for (int s = 0; s < 4; s++) {
        if (!a.palette_present[s]) { continue; }
        if (arc_art_palette(&a, s, out->pals[s]) != ARC_FMT_OK) { continue; }
        /* SA-02 §3 & ArcNET EditorArtPreviewBuilder.cs:204-213 (UsesExplicitPaletteAlpha):
         * Palette index 0 is always the transparency key; non-key entries on disk carry
         * (B,G,R,A). If all entries 1..255 have alpha == 0, default them to 0xFF (opaque);
         * otherwise preserve explicit per-entry alpha. */
        out->pals[s][0] = 0u;
        int has_explicit_alpha = 0;
        for (int i = 1; i < 256; i++) {
            if ((out->pals[s][i] >> 24) != 0u) {
                has_explicit_alpha = 1;
                break;
            }
        }
        if (!has_explicit_alpha) {
            for (int i = 1; i < 256; i++) {
                out->pals[s][i] |= 0xFF000000u;
            }
        }
        out->pal_ok[s] = 1u;
    }
    if (!out->pal_ok[slot]) { return -1; }

    uint32_t nframes = a.hdr.frames;
    size_t path_len = strlen(path);
    char *path_copy = (char *)malloc(path_len + 1);
    arc_art_frame *frames = nframes
        ? (arc_art_frame *)calloc(nframes, sizeof *frames) : NULL;
    size_t *offs = nframes
        ? (size_t *)calloc(nframes, sizeof *offs) : NULL;
    if (!path_copy || (nframes && (!frames || !offs))) {
        free(path_copy);
        free(frames);
        free(offs);
        return -1;
    }
    memcpy(path_copy, path, path_len + 1);

    size_t off = a.pixel_off;
    for (uint32_t i = 0; i < nframes; i++) {
        if (arc_art_frame_header(&a, i, &frames[i]) != ARC_FMT_OK) {
            free(path_copy);
            free(frames);
            free(offs);
            return -1;
        }
        offs[i] = off;
        off += frames[i].data_size;
    }

    a.buf = NULL; /* do not retain raw file pointer */
    out->id = id;
    out->path = path_copy;
    out->art = a;
    out->frames = frames;
    out->blob_offs = offs;
    out->used = 1;
    return 0;
}

static const parsed_art *parsed_insert(arc_artres *ar, const parsed_art *pa)
{
    if ((ar->parsed_cnt + 1) * 2 > ar->parsed_cap) {
        if (parsed_grow(ar) != 0) { return NULL; }
    }
    size_t mask = ar->parsed_cap - 1;
    size_t slot = (size_t)pa->id & mask;
    while (ar->parsed_tab[slot].used) { slot = (slot + 1) & mask; }
    ar->parsed_tab[slot] = *pa;
    ar->parsed_cnt++;
    ar->parse_count++;
    return &ar->parsed_tab[slot];
}

/* Decode callback (arc_cache_loader): key.id is the path hash, key.sub the
 * file-order frame index, user the arc_artres. Reuses the cached parsed_art
 * (header + frame table + blob offsets + palette) when already parsed; parses
 * on the first miss for an ART resource and commits only on a valid decode. */
static int art_loader(arc_cache_key key, void *user, void **out_data, size_t *out_size)
{
    arc_artres *ar = (arc_artres *)user;
    if (!ar->pending_path) { return -1; }

    void  *raw = NULL;
    void  *owned = NULL;
    size_t rawlen = 0;
    if (raw_read(ar, key.id, ar->pending_path, &raw, &rawlen, &owned) != 0) {
        return -1;
    }

    const parsed_art *pa = parsed_find(ar, key.id, ar->pending_path);
    parsed_art temp_pa;
    int is_new_pa = 0;
    if (!pa) {
        if (parsed_build(ar, key.id, ar->pending_path,
                         (const uint8_t *)raw, rawlen, &temp_pa) != 0) {
            free(owned);
            return -1;
        }
        pa = &temp_pa;
        is_new_pa = 1;
    }

    uint32_t want_pal_tag = (uint32_t)(key.sub >> 28);
    uint32_t frame_idx = key.sub & 0x0FFFFFFFu;
    if (frame_idx >= pa->art.hdr.frames) {
        if (is_new_pa) { parsed_entry_free(&temp_pa); }
        free(owned);
        return -1;
    }

    int pal_slot = (want_pal_tag == 0u) ? pa->default_slot : ((int)(want_pal_tag - 1u) & 3);
    if (pal_slot < 0 || pal_slot >= 4 || !pa->pal_ok[pal_slot]) {
        pal_slot = pa->default_slot;
    }
    const uint32_t *pal = pa->pals[pal_slot];

    const arc_art_frame *fh = &pa->frames[frame_idx];
    size_t blob_off = pa->blob_offs[frame_idx];
    if (blob_off > rawlen || fh->data_size > rawlen - blob_off) {
        if (is_new_pa) { parsed_entry_free(&temp_pa); }
        free(owned);
        return -1;
    }

    uint64_t px = (uint64_t)fh->width * fh->height;
    if (px == 0 || px > ARC_ARTRES_MAX_PIXELS) {
        if (is_new_pa) { parsed_entry_free(&temp_pa); }
        free(owned);
        return -1;
    }

    /* Wider legacy frames still decode, but need full-row blitting because
     * their half-open end columns cannot be represented by uint16_t. */
    int have_spans = fh->width <= UINT16_MAX;
    size_t spans_sz = have_spans ? (size_t)fh->height * 2u * sizeof(uint16_t) : 0;
    size_t blob_sz = sizeof(art_blob) + (size_t)px * sizeof(uint32_t) + spans_sz;
    art_blob *blob = (art_blob *)malloc(blob_sz);
    if (!blob) {
        if (is_new_pa) { parsed_entry_free(&temp_pa); }
        free(owned);
        return -1;
    }

    /* Decode directly from the precomputed blob offset without reparsing or
     * re-walking the frame table. */
    uint8_t *idx = (uint8_t *)malloc((size_t)px);
    if (!idx) {
        free(blob);
        if (is_new_pa) { parsed_entry_free(&temp_pa); }
        free(owned);
        return -1;
    }
    if (arc_art_decode_blob(fh, (const uint8_t *)raw + blob_off,
                            fh->data_size, idx, (size_t)px) != ARC_FMT_OK) {
        free(idx);
        free(blob);
        if (is_new_pa) { parsed_entry_free(&temp_pa); }
        free(owned);
        return -1;
    }
    blob->w = fh->width;
    blob->h = fh->height;
    blob->row_x0 = have_spans ? (uint16_t *)(blob->argb + (size_t)px) : NULL;
    blob->row_x1 = have_spans ? blob->row_x0 + blob->h : NULL;
    blob->has_partial_alpha = 0;
    blob->spans_solid = 1;
    for (uint32_t y = 0; y < blob->h; y++) {
        size_t off = (size_t)y * blob->w;
        uint32_t x0 = blob->w, x1 = 0, opaque = 0;
        for (uint32_t x = 0; x < blob->w; x++) {
            uint32_t c = pal[idx[off + x]];
            blob->argb[off + x] = c;
            uint32_t a = c >> 24;
            if (a != 0u) {
                if (x0 == blob->w) { x0 = x; }
                x1 = x + 1u;
                if (a != 255u) { blob->has_partial_alpha = 1; }
            }
            if (a == 255u) { opaque++; }
        }
        if (x1 == 0u) { x0 = 0; }
        if (opaque != x1 - x0) { blob->spans_solid = 0; }
        if (have_spans) {
            blob->row_x0[y] = (uint16_t)x0;
            blob->row_x1[y] = (uint16_t)x1;
        }
    }
    free(idx);
    free(owned);

    if (is_new_pa) {
        if (!parsed_insert(ar, &temp_pa)) {
            parsed_entry_free(&temp_pa);
            free(blob);
            return -1;
        }
    }

    *out_data = blob;
    *out_size = blob_sz;
    return 0;
}

/* ---------------------------------------------------------------- lifecycle - */
arc_artres *arc_artres_new_with_cache(arc_map_source src, arc_cache *cache,
                                      int palette_slot)
{
    if (!src.read || !cache) { return NULL; }
    arc_artres *ar = (arc_artres *)calloc(1, sizeof *ar);
    if (!ar) { return NULL; }
    ar->src = src;
    ar->cache = cache;
    ar->owns_cache = 0;
    ar->palette_slot = palette_slot;
    ar->pin_epoch = 1;
    arc_cache_set_tag_free(cache, ARC_CACHE_TAG_ART, NULL);
    return ar;
}

arc_artres *arc_artres_new(arc_map_source src, size_t budget_bytes, int palette_slot)
{
    if (!src.read) { return NULL; }
    size_t budget = budget_bytes ? budget_bytes : ARC_CACHE_DEFAULT_BUDGET;
    arc_cache *cache = arc_cache_new(budget, NULL); /* blobs are one malloc -> free() */
    if (!cache) { return NULL; }
    arc_artres *ar = arc_artres_new_with_cache(src, cache, palette_slot);
    if (!ar) { arc_cache_free(cache); return NULL; }
    ar->owns_cache = 1;
    return ar;
}

void arc_artres_free(arc_artres *ar)
{
    if (!ar) { return; }
    arc_artres_view_end(ar);     /* drop any pins before freeing/trimming cache */
    parsed_clear(ar);
    raw_clear(ar);
    free(ar->parsed_tab);
    if (ar->owns_cache) {
        arc_cache_free(ar->cache);
    } else {
        arc_cache_trim_tag(ar->cache, ARC_CACHE_TAG_ART);
    }
    free(ar);
}

arc_cache *arc_artres_cache(arc_artres *ar)
{
    return ar ? ar->cache : NULL;
}

/* ------------------------------------------------------------- visible pass - */
void arc_artres_view_begin(arc_artres *ar)
{
    if (!ar) { return; }
    arc_artres_view_end(ar);     /* defensively close a pass left open */
    ar->in_pass = 1;
}

static const art_blob *artres_use_blob_id(arc_artres *ar, uint64_t id,
                                          const char *art_path, uint32_t frame,
                                          int palette_slot)
{
    if (!ar || !art_path || frame > 0x0FFFFFFFu) { return NULL; }
    uint32_t sub = frame;
    if (palette_slot >= 0 && palette_slot < 4 && palette_slot != ar->palette_slot) {
        sub = (frame & 0x0FFFFFFFu) | ((uint32_t)(palette_slot + 1) << 28);
    }
    arc_cache_key key = { id, sub };
    size_t slot = (size_t)(key.id ^ (uint64_t)key.sub *
                           UINT64_C(0x9E3779B97F4A7C15)) & 1023u;
    size_t pin = ar->npinned;
    while (ar->pin_ht_epoch[slot] == ar->pin_epoch) {
        pin = ar->pin_ht[slot];
        if (ar->pinned_keys[pin].id == key.id &&
            ar->pinned_keys[pin].sub == key.sub) { break; }
        pin = ar->npinned;
        slot = (slot + 1u) & 1023u;
    }
    if (pin == ar->npinned && ar->npinned >= ARC_ARTRES_MAX_VISIBLE) {
        ar->pass_rejects++;
        return NULL;
    }
    ar->pending_path = art_path;
    arc_cache_entry *e = arc_cache_acquire_tagged(
        ar->cache, ARC_CACHE_TAG_ART, key, art_loader, ar);
    ar->pending_path = NULL;
    if (!e) { return NULL; }

    if (pin < ar->npinned) {
        arc_cache_release(ar->cache, e); /* retain just the original pass pin */
    } else {
        ar->pin_ht[slot] = (uint16_t)ar->npinned;
        ar->pin_ht_epoch[slot] = ar->pin_epoch;
        ar->pinned_keys[ar->npinned] = key;
        ar->pinned[ar->npinned++] = e; /* released at view_end */
    }

    return (const art_blob *)arc_cache_data(e, NULL);
}

static const art_blob *artres_use_blob(arc_artres *ar, const char *art_path,
                                       uint32_t frame, int palette_slot)
{
    if (!ar || !art_path || frame > 0x0FFFFFFFu) { return NULL; }
    return artres_use_blob_id(ar, path_id(art_path), art_path, frame, palette_slot);
}

const uint32_t *arc_artres_use_pal(arc_artres *ar, const char *art_path,
                                   uint32_t frame, int palette_slot,
                                   uint32_t *w_out, uint32_t *h_out)
{
    if (w_out) { *w_out = 0; }
    if (h_out) { *h_out = 0; }
    const art_blob *blob = artres_use_blob(ar, art_path, frame, palette_slot);
    if (!blob) { return NULL; }
    if (w_out) { *w_out = blob->w; }
    if (h_out) { *h_out = blob->h; }
    return blob->argb;
}

static void artres_span_outputs(const art_blob *blob,
                                uint32_t *out_w, uint32_t *out_h,
                                const uint16_t **out_x0, const uint16_t **out_x1,
                                int *out_partial_alpha, int *out_spans_solid)
{
    if (out_w) { *out_w = blob ? blob->w : 0; }
    if (out_h) { *out_h = blob ? blob->h : 0; }
    if (out_x0) { *out_x0 = blob ? blob->row_x0 : NULL; }
    if (out_x1) { *out_x1 = blob ? blob->row_x1 : NULL; }
    if (out_partial_alpha) { *out_partial_alpha = blob ? blob->has_partial_alpha : 0; }
    if (out_spans_solid) { *out_spans_solid = blob ? blob->spans_solid : 0; }
}

const uint32_t *arc_artres_use_pal_spans(arc_artres *ar, const char *path,
                                         uint32_t frame, uint8_t pal_id,
                                         uint32_t *out_w, uint32_t *out_h,
                                         const uint16_t **out_x0,
                                         const uint16_t **out_x1,
                                         int *out_partial_alpha,
                                         int *out_spans_solid)
{
    artres_span_outputs(NULL, out_w, out_h, out_x0, out_x1,
                        out_partial_alpha, out_spans_solid);
    const art_blob *blob = artres_use_blob(ar, path, frame, pal_id);
    if (!blob) { return NULL; }
    artres_span_outputs(blob, out_w, out_h, out_x0, out_x1,
                        out_partial_alpha, out_spans_solid);
    return blob->argb;
}

const uint32_t *arc_artres_use_parsed_spans(arc_artres *ar,
                                           const arc_artres_parsed *pa,
                                           uint32_t frame, uint8_t pal_id,
                                           uint32_t *out_w, uint32_t *out_h,
                                           const uint16_t **out_x0,
                                           const uint16_t **out_x1,
                                           int *out_partial_alpha,
                                           int *out_spans_solid)
{
    artres_span_outputs(NULL, out_w, out_h, out_x0, out_x1,
                        out_partial_alpha, out_spans_solid);
    if (!ar || !pa || !pa->used || !pa->path) { return NULL; }

    /* On a decoded cache miss, art_loader finds this entry by ID and path.
     * It only inserts on a parsed miss, so this call keeps the handle valid. */
    const art_blob *blob = artres_use_blob_id(ar, pa->id, pa->path, frame, pal_id);
    if (!blob) { return NULL; }
    artres_span_outputs(blob, out_w, out_h, out_x0, out_x1,
                        out_partial_alpha, out_spans_solid);
    return blob->argb;
}

const uint32_t *arc_artres_use(arc_artres *ar, const char *art_path,
                               uint32_t frame, uint32_t *w_out, uint32_t *h_out)
{
    return arc_artres_use_pal(ar, art_path, frame, ar ? ar->palette_slot : 0,
                              w_out, h_out);
}

void arc_artres_view_end(arc_artres *ar)
{
    if (!ar) { return; }
    for (size_t i = 0; i < ar->npinned; i++) {
        arc_cache_release(ar->cache, ar->pinned[i]);
    }
    ar->npinned = 0;
    ar->in_pass = 0;
    if (++ar->pin_epoch == 0) {
        memset(ar->pin_ht_epoch, 0, sizeof ar->pin_ht_epoch);
        ar->pin_epoch = 1;
    }
}

size_t arc_artres_transition(arc_artres *ar)
{
    if (!ar) { return 0; }
    arc_artres_view_end(ar);
    parsed_clear(ar);
    raw_clear(ar);
    return arc_cache_trim(ar->cache);
}

/* ------------------------------------------------------------ observability - */
void arc_artres_cache_stats(const arc_artres *ar, arc_cache_stats *out)
{
    if (!out) { return; }
    if (!ar) { memset(out, 0, sizeof *out); return; }
    arc_cache_get_stats(ar->cache, out);
    out->rejects += ar->pass_rejects;
    out->by_tag[ARC_CACHE_TAG_ART].rejects += ar->pass_rejects;
}

size_t arc_artres_pinned(const arc_artres *ar) { return ar ? ar->npinned : 0; }

uint64_t arc_artres_parse_count(const arc_artres *ar)
{
    return ar ? ar->parse_count : 0;
}

size_t arc_artres_parsed_count(const arc_artres *ar)
{
    return ar ? ar->parsed_cnt : 0;
}

const arc_art *arc_artres_parsed_art(const arc_artres *ar, const char *art_path)
{
    if (!ar || !art_path) { return NULL; }
    const parsed_art *pa = parsed_find(ar, path_id(art_path), art_path);
    return pa ? &pa->art : NULL;
}

const arc_artres_parsed *arc_artres_touch_parsed(arc_artres *ar, const char *art_path)
{
    if (!ar || !art_path) { return NULL; }
    uint64_t id = path_id(art_path);
    const parsed_art *pa = parsed_find(ar, id, art_path);
    if (!pa) {
        if (!ar->src.read) { return NULL; }
        void *raw = NULL;
        void *owned = NULL;
        size_t rawlen = 0;
        if (raw_read(ar, id, art_path, &raw, &rawlen, &owned) != 0) {
            return NULL;
        }
        parsed_art entry;
        if (parsed_build(ar, id, art_path, (const uint8_t *)raw, rawlen, &entry) != 0) {
            free(owned);
            return NULL;
        }
        free(owned);
        pa = parsed_insert(ar, &entry);
        if (!pa) { parsed_entry_free(&entry); }
    }
    return pa;
}

const arc_art *arc_artres_touch(arc_artres *ar, const char *art_path)
{
    const arc_artres_parsed *pa = arc_artres_touch_parsed(ar, art_path);
    return pa ? &pa->art : NULL;
}

const arc_art *arc_artres_parsed_get_art(const arc_artres_parsed *pa)
{
    return pa ? &pa->art : NULL;
}

uint64_t arc_artres_parsed_id(const arc_artres_parsed *pa)
{
    return pa ? pa->id : 0u;
}

const arc_art_frame *arc_artres_parsed_frames(const arc_artres *ar,
                                              const char *art_path,
                                              uint32_t *count_out)
{
    if (count_out) { *count_out = 0; }
    if (!ar || !art_path) { return NULL; }
    const parsed_art *pa = parsed_find(ar, path_id(art_path), art_path);
    if (!pa) { return NULL; }
    if (count_out) { *count_out = pa->art.hdr.frames; }
    return pa->frames;
}

int arc_artres_frame_dims(arc_artres *ar, const char *art_path,
                          uint32_t frame, uint32_t *w_out, uint32_t *h_out)
{
    return arc_artres_frame_metrics(ar, art_path, frame, w_out, h_out, NULL, NULL);
}

int arc_artres_frame_metrics(arc_artres *ar, const char *art_path,
                             uint32_t frame, uint32_t *w_out, uint32_t *h_out,
                             int32_t *cx_out, int32_t *cy_out)
{
    if (w_out) { *w_out = 0; }
    if (h_out) { *h_out = 0; }
    if (cx_out) { *cx_out = 0; }
    if (cy_out) { *cy_out = 0; }
    if (!ar || !art_path) { return -1; }

    uint64_t id = path_id(art_path);
    const parsed_art *pa = parsed_find(ar, id, art_path);
    if (!pa) {
        if (!ar->src.read) { return -1; }
        void *raw = NULL;
        void *owned = NULL;
        size_t rawlen = 0;
        if (raw_read(ar, id, art_path, &raw, &rawlen, &owned) != 0) {
            return -1;
        }
        parsed_art entry;
        if (parsed_build(ar, id, art_path, (const uint8_t *)raw, rawlen, &entry) != 0) {
            free(owned);
            return -1;
        }
        free(owned);

        if (frame >= entry.art.hdr.frames) {
            parsed_entry_free(&entry);
            return -1;
        }
        const arc_art_frame *fh_new = &entry.frames[frame];
        uint64_t px_new = (uint64_t)fh_new->width * (uint64_t)fh_new->height;
        if (px_new == 0 || px_new > ARC_ARTRES_MAX_PIXELS) {
            parsed_entry_free(&entry);
            return -1;
        }

        pa = parsed_insert(ar, &entry);
        if (!pa) { parsed_entry_free(&entry); }
    }
    return arc_artres_parsed_frame_metrics(pa, frame, w_out, h_out, cx_out, cy_out);
}

int arc_artres_parsed_frame_metrics(const arc_artres_parsed *pa, uint32_t frame,
                                    uint32_t *w_out, uint32_t *h_out,
                                    int32_t *cx_out, int32_t *cy_out)
{
    if (!pa || !pa->used || frame >= pa->art.hdr.frames) { return -1; }
    const arc_art_frame *fh = &pa->frames[frame];
    uint64_t px = (uint64_t)fh->width * (uint64_t)fh->height;
    if (px == 0 || px > ARC_ARTRES_MAX_PIXELS) { return -1; }

    if (w_out) { *w_out = fh->width; }
    if (h_out) { *h_out = fh->height; }
    if (cx_out) { *cx_out = fh->center_x; }
    if (cy_out) { *cy_out = fh->center_y; }
    return 0;
}

uint64_t arc_artres_pass_rejects(const arc_artres *ar)
{
    return ar ? ar->pass_rejects : 0;
}

