/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DAT / PATCHn archive reader (SA-01, docs/spec/vfs-order.md).
 *
 * One container format for *.dat and *.PATCHn. Only the 28-byte footer and the
 * entry table are read on open; entry payloads are read and (zlib) inflated
 * lazily in dat_read(). All integers are little-endian, read byte-wise (no
 * unaligned casts), no float. Non-DAT files (bad magic/footer, e.g. the Inno
 * uninstaller unins000.dat) are rejected by dat_open(). */
#ifndef ARCPORT_VFS_DAT_H
#define ARCPORT_VFS_DAT_H

#include <stddef.h>
#include <stdint.h>

/* On-disk entry flags (SA-01 §1). Runtime-only ArcNET flags (0x100/0x200/0x800)
 * are not on-disk fields and are never seen here. */
#define DAT_FLAG_PLAIN      0x1u    /* stored; size_packed == size_unpacked      */
#define DAT_FLAG_COMPRESSED 0x2u    /* zlib stream (78 xx + deflate + adler32)   */
#define DAT_FLAG_DIRECTORY  0x400u  /* pseudo-entry, no data; skipped by reader  */

typedef struct {
    const char *name;        /* normalised: lower-case, '\\' separators, NUL-terminated */
    uint32_t    flags;
    int32_t     size_unpacked;
    int32_t     size_packed;
    int32_t     offset;      /* data offset, relative to baseOffset */
} dat_entry;

typedef struct dat_archive dat_archive;

/* Per-archive counters for entry values that SA-01 (docs/spec/vfs-order.md)
 * describes but does not positively define as corrupt. The reader keeps these
 * entries (dropping them could discard valid data the spec simply does not yet
 * nail down) and counts them here so `verify` can warn and the real-data run
 * can quantify them. Both are open spec questions (vfs-order.md §6 V6/V7). */
typedef struct {
    size_t names_unterminated; /* file entry with no NUL inside its name_len field */
    size_t flags_unexpected;   /* non-directory entry flags not exactly 0x1 or 0x2  */
} dat_stats;

/* Open and parse an archive. Returns NULL on error (err filled, if err != NULL).
 *
 * On a NULL return, when oom != NULL, *oom is set to 1 if the failure was an
 * allocation failure (out of memory) and left untouched for every other cause
 * (missing/too-small/bad-magic/corrupt archive). This lets the caller tell a
 * transient OOM — which must fail the whole VFS open closed — apart from a
 * genuinely unopenable archive, which is a counted open failure. CR finding.
 * dat_open() is the oom-agnostic shorthand (oom == NULL). */
dat_archive *dat_open_ex(const char *path, char *err, size_t errlen, int *oom);
dat_archive *dat_open(const char *path, char *err, size_t errlen);
void         dat_close(dat_archive *a);

size_t           dat_count(const dat_archive *a);   /* file entries (directories excluded) */
const dat_entry *dat_at(const dat_archive *a, size_t i);
const char      *dat_path(const dat_archive *a);    /* archive file path */

/* Read + inflate one entry into out (outlen must be >= e->size_unpacked).
 * Returns 0 on success, nonzero on error (err filled). */
int dat_read(dat_archive *a, const dat_entry *e, void *out, size_t outlen,
             char *err, size_t errlen);

/* Read + inflate by raw entry fields, without a dat_entry. Same semantics and
 * bounds checks as dat_read; lets a caller that has copied the entry metadata
 * into its own compact index read the payload after the archive's parsed entry
 * table has been released with dat_detach_index() (B-050/D-048). */
int dat_read_raw(dat_archive *a, int32_t offset, int32_t size_packed,
                 int32_t size_unpacked, uint32_t flags, void *out, size_t outlen,
                 char *err, size_t errlen);

/* Release the parsed entry table + name arena, keeping only the open file and
 * the geometry needed by dat_read_raw() (fp, base offset, data-region end).
 * After this dat_count() is 0 and dat_at() returns NULL, but dat_read_raw()
 * still works. The VFS calls this once it has copied every entry into its own
 * compact index, so the per-archive index no longer counts toward RSS (B-050).
 * A standalone archive (never detached) keeps its full index. */
void dat_detach_index(dat_archive *a);

/* Bytes used by this archive's in-memory index (struct + entries + name arena). */
size_t dat_index_bytes(const dat_archive *a);

/* Spec-tolerated anomaly counters gathered during dat_open (all-zero for a
 * clean archive). See dat_stats and vfs-order.md §6 V6/V7. */
dat_stats dat_stats_of(const dat_archive *a);

#endif /* ARCPORT_VFS_DAT_H */
