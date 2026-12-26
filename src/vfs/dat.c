/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DAT / PATCHn archive reader. See dat.h and docs/spec/vfs-order.md (SA-01). */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "vfs/dat.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <zlib.h>

#define DAT_MAGIC_1TAD 0x44415431u /* "1TAD" little-endian                 */
#define DAT_MAGIC_TAD  0x44415420u /* " TAD" variant (SPIKE V5, unobserved) */
#define DAT_FOOTER     28          /* GUID(16) + magic(4) + nts(4) + V(4)   */
#define DAT_ENTRY_META 20          /* reserved(4)+flags(4)+unpk(4)+pk(4)+off(4) */

struct dat_archive {
    FILE      *fp;
    uint8_t   *map;
    size_t     map_len;
    char      *path;
    long long  file_size;    /* L          */
    long long  base_offset;  /* L - S - V  (0 in every observed archive) */
    long long  data_end;     /* L - V = entry-table start; payloads end here */
    dat_entry *entries;
    size_t     count;
    char      *names;        /* compact arena; entry->name points inside */
    size_t     names_len;    /* name bytes actually used (<= names_cap) */
    size_t     names_cap;    /* name-arena bytes allocated and retained */
    size_t     entries_cap;  /* dat_entry slots allocated and retained (>= count) */
    dat_stats  stats;        /* spec-tolerated anomalies counted at open (V6/V7) */
};

/* Little-endian byte-wise reads (no unaligned casts). */
static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int32_t rd_i32(const uint8_t *p) { return (int32_t)rd_u32(p); }

static void seterr(char *err, size_t n, const char *msg)
{
    if (err && n) { snprintf(err, n, "%s", msg); }
}

static int read_at(FILE *fp, long long off, void *buf, size_t n)
{
    if (off < 0) { return -1; }
    if (n == 0) { return 0; }
#if defined(__unix__) || defined(__APPLE__)
#if LLONG_MAX > INT64_MAX
    if (off > (long long)INT64_MAX) { return -1; }
#endif
    if (n - 1 > (uintmax_t)(INT64_MAX - off)) { return -1; }

    int fd = fileno(fp);
    uint8_t *dst = buf;
    size_t rem = n;
    long long cur_off = off;
    while (rem > 0) {
        off_t pos = (off_t)cur_off;
        if ((long long)pos != cur_off) { return -1; }
        size_t chunk = rem > (size_t)SSIZE_MAX ? (size_t)SSIZE_MAX : rem;
        ssize_t r = pread(fd, dst, chunk, pos);
        if (r < 0 && errno == EINTR) { continue; }
        if (r <= 0) { return -1; }
        rem -= (size_t)r;
        if (rem > 0) {
            dst += r;
            cur_off += r;
        }
    }
    return 0;
#elif defined(_WIN32)
    _lock_file(fp);
    int ok = (_fseeki64(fp, off, SEEK_SET) == 0 && fread(buf, 1, n, fp) == n);
    _unlock_file(fp);
    return ok ? 0 : -1;
#else
    /* Single-threaded fallback; prefetch_sdl disables concurrent reads here. */
    if (fseek(fp, (long)off, SEEK_SET) != 0) { return -1; }
    return fread(buf, 1, n, fp) == n ? 0 : -1;
#endif
}

/* Normalise a raw name field into dst: truncate at first NUL (bytes after it
 * are padding), lower-case ASCII, '/' -> '\\'. Returns stored length. */
static size_t normalise_name(char *dst, const uint8_t *src, size_t max)
{
    size_t i = 0;
    for (; i < max && src[i]; i++) {
        unsigned char c = src[i];
        if (c == '/') { c = '\\'; }
        dst[i] = (char)tolower(c);
    }
    dst[i] = '\0';
    return i;
}

dat_archive *dat_open_ex(const char *path, char *err, size_t errlen, int *oom)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { seterr(err, errlen, "cannot open file"); return NULL; }

    long long L;
    if (fseek(fp, 0, SEEK_END) != 0 || (L = ftell(fp)) < 0) {
        seterr(err, errlen, "cannot size file"); fclose(fp); return NULL;
    }
    if (L < DAT_FOOTER) { seterr(err, errlen, "too small for a DAT footer"); fclose(fp); return NULL; }

    uint8_t foot[DAT_FOOTER];
    if (read_at(fp, L - DAT_FOOTER, foot, DAT_FOOTER) != 0) {
        seterr(err, errlen, "cannot read footer"); fclose(fp); return NULL;
    }
    uint32_t magic = rd_u32(foot + 16);
    if (magic != DAT_MAGIC_1TAD && magic != DAT_MAGIC_TAD) {
        seterr(err, errlen, "bad magic: not a DAT archive"); fclose(fp); return NULL;
    }
    long long V = (long long)rd_u32(foot + 24); /* entry_table_offset */
    if (V < DAT_FOOTER || V > L) {
        seterr(err, errlen, "entry table offset out of range"); fclose(fp); return NULL;
    }
    long long table_start = L - V;      /* count i32 lives here */
    long long s_pos       = table_start - 4;
    if (s_pos < 0) { seterr(err, errlen, "size field out of range"); fclose(fp); return NULL; }

    uint8_t sbuf[4];
    if (read_at(fp, s_pos, sbuf, 4) != 0) {
        seterr(err, errlen, "cannot read size field"); fclose(fp); return NULL;
    }
    long long S = (long long)rd_u32(sbuf);
    long long base_offset = L - S - V;

    /* Entry-table region: [table_start, L-28), length V-28, = count(4) + entries. */
    long long tbl_len = V - DAT_FOOTER;
    if (tbl_len < 4) { seterr(err, errlen, "entry table too small"); fclose(fp); return NULL; }
    if (tbl_len > 256LL * 1024 * 1024) { /* sanity ceiling, not a format limit */
        seterr(err, errlen, "entry table implausibly large"); fclose(fp); return NULL;
    }
    uint8_t *tbl = malloc((size_t)tbl_len);
    if (!tbl) { seterr(err, errlen, "out of memory (table)"); if (oom) { *oom = 1; } fclose(fp); return NULL; }
    if (read_at(fp, table_start, tbl, (size_t)tbl_len) != 0) {
        seterr(err, errlen, "cannot read entry table"); free(tbl); fclose(fp); return NULL;
    }

    /* A corrupt count must not drive a huge allocation: the smallest possible
     * entry is name_len(4) + name(0) + metadata(20) = 24 bytes. */
    int32_t count = rd_i32(tbl);
    if (count < 0 || (long long)count > (tbl_len - 4) / (4 + DAT_ENTRY_META)) {
        seterr(err, errlen, "implausible entry count"); free(tbl); fclose(fp); return NULL;
    }

    dat_archive *a = calloc(1, sizeof *a);
    if (!a) { seterr(err, errlen, "out of memory"); if (oom) { *oom = 1; } free(tbl); fclose(fp); return NULL; }
    a->fp = fp;
#if defined(__unix__) || defined(__APPLE__)
    if (L > 0 && (uint64_t)L <= SIZE_MAX) {
        void *mapped = mmap(NULL, (size_t)L, PROT_READ, MAP_PRIVATE, fileno(fp), 0);
        if (mapped != MAP_FAILED) {
            a->map = mapped;
            a->map_len = (size_t)L;
        }
    }
#endif
    a->file_size = L;
    a->base_offset = base_offset;
    a->data_end = table_start;  /* data blobs live in [0, L-V); table/footer follow */
    a->path = malloc(strlen(path) + 1);
    if (!a->path) { seterr(err, errlen, "out of memory"); if (oom) { *oom = 1; } free(tbl); dat_close(a); return NULL; }
    memcpy(a->path, path, strlen(path) + 1);

    /* Worst case: every entry is a file. Name arena bounded by table size. */
    a->entries = count ? malloc((size_t)count * sizeof *a->entries) : NULL;
    a->names   = malloc((size_t)tbl_len);
    if ((count && !a->entries) || !a->names) {
        seterr(err, errlen, "out of memory (index)");
        if (oom) { *oom = 1; }
        free(tbl); dat_close(a); return NULL;
    }
    /* These buffers are sized for the worst case (every record a file, the
     * whole table as names) and kept at that size for the archive's life, so
     * directory pseudo-entries and name padding stay allocated. Record the
     * retained capacity, not just the used bytes, so dat_index_bytes reports
     * the true footprint the VIM1S budget must account for (CR finding). */
    a->entries_cap = (size_t)count;
    a->names_cap   = (size_t)tbl_len;

    size_t pos = 4;                /* cursor into tbl, after count */
    size_t noff = 0;               /* cursor into name arena       */
    for (int32_t i = 0; i < count; i++) {
        if (pos + 4 > (size_t)tbl_len) { goto corrupt; }
        int32_t name_len = rd_i32(tbl + pos); pos += 4;
        if (name_len < 0 || (size_t)name_len > (size_t)tbl_len - pos) { goto corrupt; }
        const uint8_t *raw = tbl + pos; pos += (size_t)name_len;
        if (pos + DAT_ENTRY_META > (size_t)tbl_len) { goto corrupt; }
        /* reserved u32 at tbl+pos skipped (SPIKE V4) */
        uint32_t flags        = rd_u32(tbl + pos + 4);
        int32_t  size_unpacked = rd_i32(tbl + pos + 8);
        int32_t  size_packed   = rd_i32(tbl + pos + 12);
        int32_t  offset        = rd_i32(tbl + pos + 16);
        pos += DAT_ENTRY_META;

        if (flags & DAT_FLAG_DIRECTORY) { continue; } /* pseudo-entry, no data */
        if (size_unpacked < 0 || size_packed < 0 || offset < 0) { goto corrupt; }

        /* SA-01 describes names as NUL-terminated and flags as exactly 0x1/0x2,
         * but does not define a missing NUL or an unexpected flag as corrupt.
         * Keep the entry (normalise_name is bounded by name_len; dat_read reads
         * a non-0x2 entry as stored and still size-checks it) and count the
         * oddity so verify can warn. Open questions V6/V7 (vfs-order.md §6). */
        if (name_len == 0 || !memchr(raw, '\0', (size_t)name_len)) {
            a->stats.names_unterminated++;
        }
        if (flags != DAT_FLAG_PLAIN && flags != DAT_FLAG_COMPRESSED) {
            a->stats.flags_unexpected++;
        }

        char *dst = a->names + noff;
        size_t slen = normalise_name(dst, raw, (size_t)name_len);
        dat_entry *e = &a->entries[a->count++];
        e->name = dst;
        e->flags = flags;
        e->size_unpacked = size_unpacked;
        e->size_packed = size_packed;
        e->offset = offset;
        noff += slen + 1;
    }
    a->names_len = noff;
    free(tbl);
    return a;

corrupt:
    seterr(err, errlen, "corrupt or truncated entry table");
    free(tbl);
    dat_close(a);
    return NULL;
}

dat_archive *dat_open(const char *path, char *err, size_t errlen)
{
    return dat_open_ex(path, err, errlen, NULL);
}

void dat_close(dat_archive *a)
{
    if (!a) { return; }
#if defined(__unix__) || defined(__APPLE__)
    if (a->map) { munmap(a->map, a->map_len); }
#endif
    if (a->fp) { fclose(a->fp); }
    free(a->entries);
    free(a->names);
    free(a->path);
    free(a);
}

size_t           dat_count(const dat_archive *a) { return a ? a->count : 0; }
const char      *dat_path(const dat_archive *a)  { return a ? a->path : NULL; }
const dat_entry *dat_at(const dat_archive *a, size_t i)
{
    return (a && i < a->count) ? &a->entries[i] : NULL;
}

int dat_read_raw(dat_archive *a, int32_t offset, int32_t size_packed,
                 int32_t size_unpacked, uint32_t flags, void *out, size_t outlen,
                 char *err, size_t errlen)
{
    if (!a || !out) { seterr(err, errlen, "bad argument"); return -1; }
    if (size_packed < 0 || size_unpacked < 0 || offset < 0) {
        seterr(err, errlen, "bad argument"); return -1;
    }
    if (outlen < (size_t)size_unpacked) { seterr(err, errlen, "output buffer too small"); return -1; }

    long long data_off = a->base_offset + offset;
    /* Payload must lie entirely in the data region [0, L-V); a non-zero
     * base_offset (S != L-V) must not let an entry read table/footer bytes. */
    if (data_off < 0 || data_off + (long long)size_packed > a->data_end) {
        seterr(err, errlen, "entry data out of bounds"); return -1;
    }

    uint8_t *owned = NULL;
    const uint8_t *packed;
    if (a->map && (uint64_t)data_off + (uint64_t)size_packed <= a->map_len) {
        packed = a->map + (size_t)data_off;
    } else {
        owned = malloc(size_packed ? (size_t)size_packed : 1);
        if (!owned) { seterr(err, errlen, "out of memory"); return -1; }
        if (read_at(a->fp, data_off, owned, (size_t)size_packed) != 0) {
            seterr(err, errlen, "cannot read entry data"); free(owned); return -1;
        }
        packed = owned;
    }

    int rc = 0;
    if (flags & DAT_FLAG_COMPRESSED) {
        uLongf dlen = (uLongf)size_unpacked;
        int z = uncompress((Bytef *)out, &dlen, packed, (uLong)size_packed);
        if (z != Z_OK) { seterr(err, errlen, "zlib inflate failed"); rc = -1; }
        else if (dlen != (uLongf)size_unpacked) { seterr(err, errlen, "inflated size mismatch"); rc = -1; }
    } else { /* stored (0x1) */
        if (size_packed != size_unpacked) { seterr(err, errlen, "stored size mismatch"); rc = -1; }
        else { memcpy(out, packed, (size_t)size_unpacked); }
    }
    free(owned);
    return rc;
}

int dat_read(dat_archive *a, const dat_entry *e, void *out, size_t outlen,
             char *err, size_t errlen)
{
    if (!e) { seterr(err, errlen, "bad argument"); return -1; }
    return dat_read_raw(a, e->offset, e->size_packed, e->size_unpacked, e->flags,
                        out, outlen, err, errlen);
}

void dat_detach_index(dat_archive *a)
{
    if (!a) { return; }
    free(a->entries); a->entries = NULL; a->entries_cap = 0;
    free(a->names);   a->names = NULL;   a->names_cap = 0; a->names_len = 0;
    a->count = 0;
}

size_t dat_index_bytes(const dat_archive *a)
{
    if (!a) { return 0; }
    return sizeof *a + a->entries_cap * sizeof(dat_entry) + a->names_cap +
           (a->path ? strlen(a->path) + 1 : 0);
}

dat_stats dat_stats_of(const dat_archive *a)
{
    dat_stats z = { 0, 0 };
    return a ? a->stats : z;
}
