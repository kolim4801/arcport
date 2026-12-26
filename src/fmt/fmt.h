/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Shared error codes for the src/fmt/ readers (ART / MES / PRO), B-009.
 *
 * Every reader returns an int status: 0 (ARC_FMT_OK) on success, a negative
 * ARC_FMT_E* code on failure. Readers never abort/assert on malformed input;
 * the caller inspects the code and (per SA-02 §5 / SA-04 §5) may substitute a
 * fallback. arc_fmt_strerror() maps a code to a short static string. */
#ifndef ARCPORT_FMT_FMT_H
#define ARCPORT_FMT_FMT_H

enum {
    ARC_FMT_OK      =  0,
    ARC_FMT_EINVAL  = -1,  /* NULL / bad argument                                */
    ARC_FMT_ETRUNC  = -2,  /* buffer too small / field runs past the end         */
    ARC_FMT_ERANGE  = -3,  /* a field holds an out-of-range / impossible value   */
    ARC_FMT_EMAGIC  = -4,  /* bad version / magic (not the expected format)      */
    ARC_FMT_ECODEC  = -5,  /* RLE or value decode failed (corrupt payload)       */
    ARC_FMT_EUNKNOWN= -6,  /* PRO: a set bit has no known wire type → cannot size */
    ARC_FMT_ENOMEM  = -7,  /* allocation failed (MES/PRO own a copy of the file) */
    ARC_FMT_EDIRS   = -9,  /* ART: Static blob-direction count k not uniquely     *
                            * resolvable from byte accounting (none/ambiguous,    *
                            * B-076). -8 is reserved as a census read-fail sentinel.*/
    ARC_FMT_ENOENT  = -10, /* a referenced resource was not found — e.g. a MOB/SEC *
                            * object references a prototype whose .pro cannot be   *
                            * located/read (B-064(c) proto inheritance). DEFINED,  *
                            * not a crash. */
    ARC_FMT_EIO     = -11, /* resource present but could not be read/indexed */
    ARC_FMT_ENULL   = -12, /* null ArtID sentinel (aid == 0) per ArcNET */
};

/* Short, static description of an ARC_FMT_* code (never NULL). */
const char *arc_fmt_strerror(int code);

#endif /* ARCPORT_FMT_FMT_H */
