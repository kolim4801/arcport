/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt/fmt.h"

const char *arc_fmt_strerror(int code)
{
    switch (code) {
    case ARC_FMT_OK:       return "ok";
    case ARC_FMT_EINVAL:   return "bad argument";
    case ARC_FMT_ETRUNC:   return "truncated / buffer too small";
    case ARC_FMT_ERANGE:   return "field value out of range";
    case ARC_FMT_EMAGIC:   return "bad version / not this format";
    case ARC_FMT_ECODEC:   return "corrupt payload (decode failed)";
    case ARC_FMT_EUNKNOWN: return "unknown field bit (wire type not in table)";
    case ARC_FMT_ENOMEM:   return "out of memory";
    case ARC_FMT_EDIRS:    return "ART static direction count not uniquely resolvable";
    case ARC_FMT_ENOENT:   return "referenced resource not found (e.g. missing prototype)";
    case ARC_FMT_EIO:      return "resource present but could not be read/indexed";
    case ARC_FMT_ENULL:    return "null ArtID sentinel (aid == 0)";
    default:               return "unknown error";
    }
}
