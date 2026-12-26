/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Shared SA-04 object codec. See object.h and docs/spec/fmt-pro.md (§2-§3) +
 * docs/spec/fmt-mob-sec.md (§0,§6). */
#include "fmt/object.h"

#include <string.h>

#include "fmt/fmt.h"
#include "fmt/rdle.h"

/* ArcNET object property wire-type tables (B-082, D-094).
 * Folded from Bia10/ArcNET (commit baa7cb5),
 * src/Formats/ArcNET.Formats/ObjectPropertyWireTypeTables.cs
 * Corrected per docs/spec/fmt-pro.md §11.5, D-103, and D-105 (B-095).
 *
 * MIT License - Copyright (c) 2026 Bia10
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
static const uint8_t s_common_wire[64] = {
    [ 0] = ARC_PRO_WT_INT32,
    [ 1] = ARC_PRO_WT_INT64,
    [ 2] = ARC_PRO_WT_INT32,
    [ 3] = ARC_PRO_WT_INT32,
    [ 4] = ARC_PRO_WT_INT32,
    [ 5] = ARC_PRO_WT_INT32_ARRAY,
    [ 6] = ARC_PRO_WT_INT32_ARRAY,
    [ 7] = ARC_PRO_WT_INT32_ARRAY,
    [ 8] = ARC_PRO_WT_INT32,
    [ 9] = ARC_PRO_WT_INT32,
    [10] = ARC_PRO_WT_INT32,
    [11] = ARC_PRO_WT_INT32,
    [12] = ARC_PRO_WT_INT32,
    [13] = ARC_PRO_WT_INT32,
    [14] = ARC_PRO_WT_INT32,
    [15] = ARC_PRO_WT_UINT32_ARRAY,
    [16] = ARC_PRO_WT_UINT32_ARRAY,
    [17] = ARC_PRO_WT_UINT32_ARRAY,
    [18] = ARC_PRO_WT_INT32,
    [19] = ARC_PRO_WT_INT32,
    [20] = ARC_PRO_WT_INT32,
    [21] = ARC_PRO_WT_INT32,
    [22] = ARC_PRO_WT_INT32,
    [23] = ARC_PRO_WT_INT32,
    [24] = ARC_PRO_WT_INT32,
    [25] = ARC_PRO_WT_INT32,
    [26] = ARC_PRO_WT_INT32,
    [27] = ARC_PRO_WT_INT32,
    [28] = ARC_PRO_WT_INT32,
    [29] = ARC_PRO_WT_INT32,
    [30] = ARC_PRO_WT_INT32_ARRAY,
    [31] = ARC_PRO_WT_SCRIPT_ARRAY,
    [32] = ARC_PRO_WT_INT32,
    [33] = ARC_PRO_WT_INT32,
    [34] = ARC_PRO_WT_INT32_ARRAY,
    [35] = ARC_PRO_WT_INT64,
    [36] = ARC_PRO_WT_FLOAT,
    [37] = ARC_PRO_WT_FLOAT,
    [38] = ARC_PRO_WT_FLOAT,
    [39] = ARC_PRO_WT_FLOAT,
    [40] = ARC_PRO_WT_FLOAT,
    [41] = ARC_PRO_WT_INT32_ARRAY,
    [42] = ARC_PRO_WT_INT32_ARRAY,
    [43] = ARC_PRO_WT_INT32_ARRAY,
    [44] = ARC_PRO_WT_INT32,
    [45] = ARC_PRO_WT_INT32,
    [46] = ARC_PRO_WT_INT32,
    [47] = ARC_PRO_WT_INT32,
    [48] = ARC_PRO_WT_STRING,
    [49] = ARC_PRO_WT_INT32,
    [50] = ARC_PRO_WT_INT32,
    [51] = ARC_PRO_WT_INT32,
    [52] = ARC_PRO_WT_INT32,
    [53] = ARC_PRO_WT_INT32,
    [54] = ARC_PRO_WT_FLOAT,
    [55] = ARC_PRO_WT_FLOAT,
    [56] = ARC_PRO_WT_FLOAT,
    [57] = ARC_PRO_WT_FLOAT,
    [58] = ARC_PRO_WT_FLOAT,
    [59] = ARC_PRO_WT_FLOAT,
    [60] = ARC_PRO_WT_FLOAT,
    [61] = ARC_PRO_WT_FLOAT,
    [62] = ARC_PRO_WT_FLOAT,
    [63] = ARC_PRO_WT_FLOAT,
};

/* Shared item fields (bits 64..86, index 0..22) */
#define ARC_PRO_ITEM_SHARED \
    [ 0] = ARC_PRO_WT_INT32, \
    [ 1] = ARC_PRO_WT_HANDLE, \
    [ 2] = ARC_PRO_WT_INT32, [ 3] = ARC_PRO_WT_INT32, [ 4] = ARC_PRO_WT_INT32, \
    [ 5] = ARC_PRO_WT_INT32, [ 6] = ARC_PRO_WT_INT32, [ 7] = ARC_PRO_WT_INT32, \
    [ 8] = ARC_PRO_WT_INT32, [ 9] = ARC_PRO_WT_INT32, [10] = ARC_PRO_WT_INT32, \
    [11] = ARC_PRO_WT_INT32, [12] = ARC_PRO_WT_INT32, [13] = ARC_PRO_WT_INT32, \
    [14] = ARC_PRO_WT_INT32, [15] = ARC_PRO_WT_INT32, [16] = ARC_PRO_WT_INT32, \
    [17] = ARC_PRO_WT_INT32, [18] = ARC_PRO_WT_INT32, [19] = ARC_PRO_WT_INT32, \
    [20] = ARC_PRO_WT_INT32, \
    [21] = ARC_PRO_WT_INT32_ARRAY, [22] = ARC_PRO_WT_INT32_ARRAY

/* Shared critter fields (bits 64..96, index 0..32) */
#define ARC_PRO_CRITTER_SHARED \
    [ 0] = ARC_PRO_WT_INT32, [ 1] = ARC_PRO_WT_INT32, \
    [ 2] = ARC_PRO_WT_INT32_ARRAY, [ 3] = ARC_PRO_WT_INT32_ARRAY, \
    [ 4] = ARC_PRO_WT_INT32_ARRAY, [ 5] = ARC_PRO_WT_INT32_ARRAY, \
    [ 6] = ARC_PRO_WT_INT32, [ 7] = ARC_PRO_WT_INT32, \
    [ 8] = ARC_PRO_WT_INT32, [ 9] = ARC_PRO_WT_INT32, \
    [10] = ARC_PRO_WT_INT32_ARRAY, [11] = ARC_PRO_WT_INT32_ARRAY, \
    [12] = ARC_PRO_WT_HANDLE, \
    [13] = ARC_PRO_WT_INT32, \
    [14] = ARC_PRO_WT_HANDLE, [15] = ARC_PRO_WT_HANDLE, [16] = ARC_PRO_WT_HANDLE, \
    [17] = ARC_PRO_WT_HANDLE, [18] = ARC_PRO_WT_HANDLE, \
    [19] = ARC_PRO_WT_INT32, \
    [20] = ARC_PRO_WT_INT32_ARRAY, \
    [21] = ARC_PRO_WT_INT32, [22] = ARC_PRO_WT_INT32, \
    [23] = ARC_PRO_WT_INT32_ARRAY, \
    [24] = ARC_PRO_WT_INT64, \
    [25] = ARC_PRO_WT_INT32, \
    [26] = ARC_PRO_WT_INT32, \
    [27] = ARC_PRO_WT_INT32, [28] = ARC_PRO_WT_INT32, \
    [29] = ARC_PRO_WT_INT32, [30] = ARC_PRO_WT_INT32, \
    [31] = ARC_PRO_WT_INT32_ARRAY, [32] = ARC_PRO_WT_INT32_ARRAY

/* Per-objectType wire tables for bits 64..159 (index = bit - 64).
 * Pinned by docs/spec/fmt-pro.md §11.5 as amended by D-103 and D-105. */
static const uint8_t s_per_type_wire[18][96] = {
    [ 0] = { /* Wall: 64-66 s, 67-68 A */
        [ 0] = ARC_PRO_WT_INT32, [ 1] = ARC_PRO_WT_INT32, [ 2] = ARC_PRO_WT_INT32,
        [ 3] = ARC_PRO_WT_INT32_ARRAY, [ 4] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 1] = { /* Portal: 64-69 s, 70-71 A */
        [ 0] = ARC_PRO_WT_INT32, [ 1] = ARC_PRO_WT_INT32, [ 2] = ARC_PRO_WT_INT32,
        [ 3] = ARC_PRO_WT_INT32, [ 4] = ARC_PRO_WT_INT32, [ 5] = ARC_PRO_WT_INT32,
        [ 6] = ARC_PRO_WT_INT32_ARRAY, [ 7] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 2] = { /* Container: 64-67 s, 68 A, 69-72 s, 73-74 A */
        [ 0] = ARC_PRO_WT_INT32, [ 1] = ARC_PRO_WT_INT32, [ 2] = ARC_PRO_WT_INT32, [ 3] = ARC_PRO_WT_INT32,
        [ 4] = ARC_PRO_WT_INT32_ARRAY,
        [ 5] = ARC_PRO_WT_INT32, [ 6] = ARC_PRO_WT_INT32, [ 7] = ARC_PRO_WT_INT32, [ 8] = ARC_PRO_WT_INT32,
        [ 9] = ARC_PRO_WT_INT32_ARRAY, [10] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 3] = { /* Scenery: 64 s, 65 H, 66-67 s, 68-69 A */
        [ 0] = ARC_PRO_WT_INT32, [ 1] = ARC_PRO_WT_HANDLE,
        [ 2] = ARC_PRO_WT_INT32, [ 3] = ARC_PRO_WT_INT32,
        [ 4] = ARC_PRO_WT_INT32_ARRAY, [ 5] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 4] = { /* Projectile: 64-66 s, 67 H, 68-69 s, 70-71 A */
        [ 0] = ARC_PRO_WT_INT32, [ 1] = ARC_PRO_WT_INT32, [ 2] = ARC_PRO_WT_INT32,
        [ 3] = ARC_PRO_WT_HANDLE,
        [ 4] = ARC_PRO_WT_INT32, [ 5] = ARC_PRO_WT_INT32,
        [ 6] = ARC_PRO_WT_INT32_ARRAY, [ 7] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 5] = { /* Weapon: shared + 96-99 s, 100-102 A, 103-120 s, 121-122 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32, [35] = ARC_PRO_WT_INT32,
        [36] = ARC_PRO_WT_INT32_ARRAY, [37] = ARC_PRO_WT_INT32_ARRAY, [38] = ARC_PRO_WT_INT32_ARRAY,
        [39] = ARC_PRO_WT_INT32, [40] = ARC_PRO_WT_INT32, [41] = ARC_PRO_WT_INT32, [42] = ARC_PRO_WT_INT32,
        [43] = ARC_PRO_WT_INT32, [44] = ARC_PRO_WT_INT32, [45] = ARC_PRO_WT_INT32, [46] = ARC_PRO_WT_INT32,
        [47] = ARC_PRO_WT_INT32, [48] = ARC_PRO_WT_INT32, [49] = ARC_PRO_WT_INT32, [50] = ARC_PRO_WT_INT32,
        [51] = ARC_PRO_WT_INT32, [52] = ARC_PRO_WT_INT32, [53] = ARC_PRO_WT_INT32, [54] = ARC_PRO_WT_INT32,
        [55] = ARC_PRO_WT_INT32, [56] = ARC_PRO_WT_INT32,
        [57] = ARC_PRO_WT_INT32_ARRAY, [58] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 6] = { /* Ammo: shared + 96-100 s, 101-102 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32,
        [35] = ARC_PRO_WT_INT32, [36] = ARC_PRO_WT_INT32,
        [37] = ARC_PRO_WT_INT32_ARRAY, [38] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 7] = { /* Armor: shared + 96-99 s, 100-101 A, 102-105 s, 106-107 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32, [35] = ARC_PRO_WT_INT32,
        [36] = ARC_PRO_WT_INT32_ARRAY, [37] = ARC_PRO_WT_INT32_ARRAY,
        [38] = ARC_PRO_WT_INT32, [39] = ARC_PRO_WT_INT32, [40] = ARC_PRO_WT_INT32, [41] = ARC_PRO_WT_INT32,
        [42] = ARC_PRO_WT_INT32_ARRAY, [43] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 8] = { /* Money: shared + 96-99 s, 100-101 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32, [35] = ARC_PRO_WT_INT32,
        [36] = ARC_PRO_WT_INT32_ARRAY, [37] = ARC_PRO_WT_INT32_ARRAY,
    },
    [ 9] = { /* Food: shared + 96-98 s, 99-100 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32,
        [35] = ARC_PRO_WT_INT32_ARRAY, [36] = ARC_PRO_WT_INT32_ARRAY,
    },
    [10] = { /* Scroll: shared + 96-98 s, 99-100 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32,
        [35] = ARC_PRO_WT_INT32_ARRAY, [36] = ARC_PRO_WT_INT32_ARRAY,
    },
    [11] = { /* Key: shared + 96-98 s, 99-100 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32,
        [35] = ARC_PRO_WT_INT32_ARRAY, [36] = ARC_PRO_WT_INT32_ARRAY,
    },
    [12] = { /* KeyRing: shared + 96 s, 97 A, 98-99 s, 100-101 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32,
        [33] = ARC_PRO_WT_INT32_ARRAY,
        [34] = ARC_PRO_WT_INT32, [35] = ARC_PRO_WT_INT32,
        [36] = ARC_PRO_WT_INT32_ARRAY, [37] = ARC_PRO_WT_INT32_ARRAY,
    },
    [13] = { /* Book: shared + 96-101 s, 102-103 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32,
        [35] = ARC_PRO_WT_INT32, [36] = ARC_PRO_WT_INT32, [37] = ARC_PRO_WT_INT32,
        [38] = ARC_PRO_WT_INT32_ARRAY, [39] = ARC_PRO_WT_INT32_ARRAY,
    },
    [14] = { /* Written: shared + 96-98 s, 99-100 A */
        ARC_PRO_ITEM_SHARED,
        [32] = ARC_PRO_WT_INT32, [33] = ARC_PRO_WT_INT32, [34] = ARC_PRO_WT_INT32,
        [35] = ARC_PRO_WT_INT32_ARRAY, [36] = ARC_PRO_WT_INT32_ARRAY,
    },
    [15] = { /* PC: shared + 128-129 s, 130 A (D-103), 131 A, 132-133 s, 134-138 A, 139 s, 140-143 A, 144 s, 145 T, 146 s, 147-148 A, 149-150 s, 151-152 A */
        ARC_PRO_CRITTER_SHARED,
        [64] = ARC_PRO_WT_INT32, [65] = ARC_PRO_WT_INT32,
        [66] = ARC_PRO_WT_INT32_ARRAY,
        [67] = ARC_PRO_WT_INT32_ARRAY,
        [68] = ARC_PRO_WT_INT32, [69] = ARC_PRO_WT_INT32,
        [70] = ARC_PRO_WT_INT32_ARRAY, [71] = ARC_PRO_WT_INT32_ARRAY,
        [72] = ARC_PRO_WT_INT32_ARRAY, [73] = ARC_PRO_WT_INT32_ARRAY, [74] = ARC_PRO_WT_INT32_ARRAY,
        [75] = ARC_PRO_WT_INT32,
        [76] = ARC_PRO_WT_INT32_ARRAY, [77] = ARC_PRO_WT_INT32_ARRAY,
        [78] = ARC_PRO_WT_INT32_ARRAY, [79] = ARC_PRO_WT_INT32_ARRAY,
        [80] = ARC_PRO_WT_INT32,
        [81] = ARC_PRO_WT_STRING,
        [82] = ARC_PRO_WT_INT32,
        [83] = ARC_PRO_WT_INT32_ARRAY, [84] = ARC_PRO_WT_INT32_ARRAY,
        [85] = ARC_PRO_WT_INT32, [86] = ARC_PRO_WT_INT32,
        [87] = ARC_PRO_WT_INT32_ARRAY, [88] = ARC_PRO_WT_INT32_ARRAY,
    },
    [16] = { /* NPC: shared + 128 s, 129 H (D-103), 130 s, 131-132 H, 133-134 s, 135 A, 136 s, 137-138 L, 139-141 s, 142 H, 143-144 s, 145-147 A, 148-150 s, 151-152 A */
        ARC_PRO_CRITTER_SHARED,
        [64] = ARC_PRO_WT_INT32,
        [65] = ARC_PRO_WT_HANDLE,
        [66] = ARC_PRO_WT_INT32,
        [67] = ARC_PRO_WT_HANDLE, [68] = ARC_PRO_WT_HANDLE,
        [69] = ARC_PRO_WT_INT32, [70] = ARC_PRO_WT_INT32,
        [71] = ARC_PRO_WT_INT32_ARRAY,
        [72] = ARC_PRO_WT_INT32,
        [73] = ARC_PRO_WT_INT64, [74] = ARC_PRO_WT_INT64,
        [75] = ARC_PRO_WT_INT32, [76] = ARC_PRO_WT_INT32, [77] = ARC_PRO_WT_INT32,
        [78] = ARC_PRO_WT_HANDLE,
        [79] = ARC_PRO_WT_INT32, [80] = ARC_PRO_WT_INT32,
        [81] = ARC_PRO_WT_INT32_ARRAY, [82] = ARC_PRO_WT_INT32_ARRAY, [83] = ARC_PRO_WT_INT32_ARRAY,
        [84] = ARC_PRO_WT_INT32, [85] = ARC_PRO_WT_INT32, [86] = ARC_PRO_WT_INT32,
        [87] = ARC_PRO_WT_INT32_ARRAY, [88] = ARC_PRO_WT_INT32_ARRAY,
    },
    [17] = { /* Trap: 64-66 s, 67-68 A */
        [ 0] = ARC_PRO_WT_INT32, [ 1] = ARC_PRO_WT_INT32, [ 2] = ARC_PRO_WT_INT32,
        [ 3] = ARC_PRO_WT_INT32_ARRAY, [ 4] = ARC_PRO_WT_INT32_ARRAY,
    },
};

#undef ARC_PRO_ITEM_SHARED
#undef ARC_PRO_CRITTER_SHARED

arc_pro_wire_type arc_pro_default_wire(uint32_t object_type, uint32_t bit, void *user)
{
    (void)user;
    if (bit < 64) {
        return (arc_pro_wire_type)s_common_wire[bit];
    }
    if (object_type < 18 && bit >= 64 && bit < 160) {
        return (arc_pro_wire_type)s_per_type_wire[object_type][bit - 64];
    }
    return ARC_PRO_WT_UNKNOWN;
}

arc_pro_wire_type arc_pro_dense_wire(uint32_t object_type, uint32_t bit)
{
    if (bit <= 35) {
        return (arc_pro_wire_type)s_common_wire[bit];
    }
    if (object_type < 18 && bit >= 64 && bit < 160) {
        return (arc_pro_wire_type)s_per_type_wire[object_type][bit - 64];
    }
    return ARC_PRO_WT_UNKNOWN;
}

unsigned arc_obj_bitmap_len(uint32_t t)
{
    switch (t) {
    case 0: case 1: case 2: case 3: case 4: case 17: return 12;  /* non-items */
    case 5: case 6: case 7: case 8: case 9: case 10:
    case 11: case 12: case 13: case 14:                return 16; /* items     */
    case 15: case 16:                                  return 20; /* PC / NPC  */
    default: return 0;                                            /* invalid   */
    }
}

static void parse_objectid(const uint8_t *p, arc_pro_objectid *o)
{
    o->oid_type = arc_rd_i16(p + 0x00);
    o->padding2 = arc_rd_i16(p + 0x02);
    o->padding4 = arc_rd_i32(p + 0x04);
    memcpy(o->raw, p, 24);
}

int arc_pro_objectid_proto_number(const arc_pro_objectid *id, int32_t *out)
{
    if (!id || id->oid_type != 1) { return 0; }  /* only A-type carries a number */
    int32_t n = arc_rd_i32(id->raw + 0x08);       /* union's first int32 (§2.1)   */
    if (out) { *out = n; }
    return 1;
}

/* Cursor over the borrowed buffer with checked advances. */
typedef struct { const uint8_t *b; size_t len, pos; } cur;

/* Is `n` bytes available from the cursor? (n is 64-bit: SAR sizes may be huge.) */
static int have(const cur *c, unsigned long long n)
{
    return n <= (unsigned long long)(c->len - c->pos);
}

/* Decode one property at c->pos (SA-04 §3). Returns an arc_pro_outcome; on
 * anything other than OK the caller stops. Fills *pr (off/len/value) on success. */
static arc_pro_outcome read_prop(cur *c, arc_pro_wire_type wt, uint32_t bit,
                                 arc_pro_prop *pr)
{
    size_t start = c->pos;
    memset(pr, 0, sizeof *pr);
    pr->bit  = bit;
    pr->type = wt;
    pr->off  = start;
    pr->present = 1;   /* a decoded prop is present unless its wire type
                          carries a presence prefix (HANDLE/INT64/SAR/STRING
                          overwrite this below); B-106 fix, D-125 */

    switch (wt) {
    case ARC_PRO_WT_INT32:
        if (!have(c, 4)) { return ARC_PRO_TRUNCATED; }
        pr->v.i32 = arc_rd_i32(c->b + c->pos); c->pos += 4; break;
    case ARC_PRO_WT_FLOAT:
        if (!have(c, 4)) { return ARC_PRO_TRUNCATED; }
        pr->v.f32_bits = arc_rd_u32(c->b + c->pos); c->pos += 4; break;
    case ARC_PRO_WT_RGB24:
        if (!have(c, 3)) { return ARC_PRO_TRUNCATED; }
        pr->v.rgb[0] = c->b[c->pos]; pr->v.rgb[1] = c->b[c->pos + 1];
        pr->v.rgb[2] = c->b[c->pos + 2]; c->pos += 3; break;
    case ARC_PRO_WT_OBJECTID:
        if (!have(c, 24)) { return ARC_PRO_TRUNCATED; }
        c->pos += 24; break;                 /* raw span preserved via off/len */
    case ARC_PRO_WT_HANDLE: {
        if (!have(c, 1)) { return ARC_PRO_TRUNCATED; }
        uint8_t presence = c->b[c->pos++];
        if (presence != 0 && presence != 1) { return ARC_PRO_INVALID; }
        pr->present = (presence == 1);
        if (pr->present) {
            if (!have(c, 24)) { return ARC_PRO_TRUNCATED; }
            c->pos += 24;
        }
        break;
    }
    case ARC_PRO_WT_INT64:
        if (!have(c, 1)) { return ARC_PRO_TRUNCATED; }
        pr->present = c->b[c->pos++] != 0;
        if (pr->present) {
            if (!have(c, 8)) { return ARC_PRO_TRUNCATED; }
            pr->v.i64 = arc_rd_i64(c->b + c->pos); c->pos += 8;
        }
        break;
    case ARC_PRO_WT_STRING: {
        if (!have(c, 1)) { return ARC_PRO_TRUNCATED; }
        pr->present = c->b[c->pos++] != 0;
        if (pr->present) {
            if (!have(c, 4)) { return ARC_PRO_TRUNCATED; }
            int32_t slen = arc_rd_i32(c->b + c->pos); c->pos += 4;
            if (slen < 0) { return ARC_PRO_INVALID; }
            unsigned long long total = (unsigned long long)slen + 1; /* + NUL */
            if (!have(c, total)) { return ARC_PRO_TRUNCATED; }
            if (c->b[c->pos + (size_t)slen] != 0) { return ARC_PRO_INVALID; }
            pr->v.str.ptr = (const char *)(c->b + c->pos);
            pr->v.str.len = (size_t)slen;
            c->pos += (size_t)total;
        }
        break;
    }
    case ARC_PRO_WT_INT32_ARRAY:
    case ARC_PRO_WT_UINT32_ARRAY:
    case ARC_PRO_WT_INT64_ARRAY:
    case ARC_PRO_WT_HANDLE_ARRAY:
    case ARC_PRO_WT_SCRIPT_ARRAY:
    case ARC_PRO_WT_QUEST_ARRAY: {
        /* SAR block (SA-04 §3.1). */
        if (!have(c, 1)) { return ARC_PRO_TRUNCATED; }
        pr->present = c->b[c->pos++] != 0;
        if (pr->present) {
            if (!have(c, 12)) { return ARC_PRO_TRUNCATED; }
            int32_t size  = arc_rd_i32(c->b + c->pos);
            int32_t count = arc_rd_i32(c->b + c->pos + 4);
            c->pos += 12;                        /* +8 = bitsetId, preserved */
            if (size < 0 || count < 0) { return ARC_PRO_INVALID; }
            if (wt == ARC_PRO_WT_HANDLE_ARRAY && size != 24) { return ARC_PRO_INVALID; }
            if (wt == ARC_PRO_WT_SCRIPT_ARRAY && size != 12) { return ARC_PRO_INVALID; }
            unsigned long long data = (unsigned long long)size * (unsigned long long)count;
            if (!have(c, data)) { return ARC_PRO_TRUNCATED; }
            c->pos += (size_t)data;
            if (!have(c, 4)) { return ARC_PRO_TRUNCATED; }
            int32_t words = arc_rd_i32(c->b + c->pos); c->pos += 4;
            if (words < 0) { return ARC_PRO_INVALID; }
            unsigned long long bits = (unsigned long long)words * 4ull;
            if (!have(c, bits)) { return ARC_PRO_TRUNCATED; }
            c->pos += (size_t)bits;
            pr->v.arr.size = size; pr->v.arr.count = count; pr->v.arr.bitset_words = words;
        }
        break;
    }
    default:
        return ARC_PRO_UNKNOWN_BIT;
    }
    pr->len = c->pos - start;
    return ARC_PRO_OK;
}

int arc_obj_outcome_code(arc_pro_outcome o)
{
    switch (o) {
    case ARC_PRO_OK:          return ARC_FMT_OK;
    case ARC_PRO_TRAILING:    return ARC_FMT_ECODEC;
    case ARC_PRO_UNKNOWN_BIT: return ARC_FMT_EUNKNOWN;
    case ARC_PRO_TRUNCATED:   return ARC_FMT_ETRUNC;
    case ARC_PRO_INVALID:     return ARC_FMT_ERANGE;
    case ARC_PRO_BAD_HEADER:  return ARC_FMT_EMAGIC;
    default:                  return ARC_FMT_ECODEC;
    }
}

/* Is the full 4-byte word `v` one of the n_accept allowed version words? */
static int version_accepted(uint32_t v, const uint32_t *accept, size_t n_accept)
{
    for (size_t i = 0; i < n_accept; i++) { if (accept[i] == v) { return 1; } }
    return 0;
}

const char *arc_pro_wire_type_name(arc_pro_wire_type w)
{
    static const char * const names[] = {
        [ARC_PRO_WT_UNKNOWN]      = "unknown",
        [ARC_PRO_WT_INT32]        = "i32",
        [ARC_PRO_WT_FLOAT]        = "f32",
        [ARC_PRO_WT_RGB24]        = "rgb24",
        [ARC_PRO_WT_OBJECTID]     = "objectid",
        [ARC_PRO_WT_INT64]        = "i64",
        [ARC_PRO_WT_STRING]       = "string",
        [ARC_PRO_WT_INT32_ARRAY]  = "i32[]",
        [ARC_PRO_WT_UINT32_ARRAY] = "u32[]",
        [ARC_PRO_WT_INT64_ARRAY]  = "i64[]",
        [ARC_PRO_WT_HANDLE_ARRAY] = "handle[]",
        [ARC_PRO_WT_SCRIPT_ARRAY] = "script[]",
        [ARC_PRO_WT_QUEST_ARRAY]  = "quest[]",
        [ARC_PRO_WT_HANDLE]       = "handle",
    };
    if ((size_t)w < sizeof(names) / sizeof(names[0]) && names[w]) {
        return names[w];
    }
    return "?";
}

int arc_obj_parse(const uint8_t *base, size_t len, size_t off,
                  const uint32_t *accept, size_t n_accept,
                  arc_pro_wire_resolver resolver, void *user, arc_obj *obj)
{
    memset(obj, 0, sizeof *obj);
    obj->start = off;
    obj->end   = off;
    obj->last_decoded_bit = -1;
    if (!base || off > len || !accept || n_accept == 0) {
        obj->outcome = ARC_PRO_BAD_HEADER; return ARC_FMT_EINVAL;
    }
    if (!resolver) { resolver = arc_pro_default_wire; }

    cur c = { base, len, off };

    /* --- GameObjectHeader (SA-04 §2) --- */
    if (!have(&c, 4)) { obj->outcome = ARC_PRO_TRUNCATED; goto done; }
    obj->version = arc_rd_i32(c.b + c.pos); c.pos += 4;
    /* Validate the full 4-byte word against the container's accepted version
     * SET (never classify from the first byte). The read value is left in
     * obj->version so a rejecting caller can still tell which anomaly it was
     * (e.g. an out-of-set version inside a .sec — fmt-mob-sec.md §6). */
    if (!version_accepted((uint32_t)obj->version, accept, n_accept)) {
        obj->outcome = ARC_PRO_BAD_HEADER; goto done;
    }
    if (!have(&c, 24)) { obj->outcome = ARC_PRO_TRUNCATED; goto done; }
    parse_objectid(c.b + c.pos, &obj->proto_id); c.pos += 24;
    if (!have(&c, 24)) { obj->outcome = ARC_PRO_TRUNCATED; goto done; }
    parse_objectid(c.b + c.pos, &obj->object_id); c.pos += 24;
    if (!have(&c, 4)) { obj->outcome = ARC_PRO_TRUNCATED; goto done; }
    obj->object_type = arc_rd_u32(c.b + c.pos); c.pos += 4;
    obj->type_valid = 1;

    obj->bitmap_len = arc_obj_bitmap_len(obj->object_type);
    if (obj->bitmap_len == 0) {                 /* objectType outside 0..17 (§2.2) */
        obj->outcome = ARC_PRO_BAD_HEADER; goto done;
    }

    /* protoId.oidType == -1 (BLOCKED) => prototype => no propCollectionItems. */
    obj->is_prototype = (obj->proto_id.oid_type == -1);
    if (!obj->is_prototype) {
        if (!have(&c, 2)) { obj->outcome = ARC_PRO_TRUNCATED; goto done; }
        obj->prop_collection_items = arc_rd_i16(c.b + c.pos); c.pos += 2;
    }

    if (!have(&c, obj->bitmap_len)) { obj->outcome = ARC_PRO_TRUNCATED; goto done; }
    const uint8_t *bitmap = c.b + c.pos;
    memcpy(obj->bitmap, bitmap, obj->bitmap_len);
    obj->bitmap_valid = 1;
    c.pos += obj->bitmap_len;

    /* --- property list: ascending bit order (SA-04 §3) --- */
    for (unsigned byte = 0; byte < obj->bitmap_len; byte++) {
        for (unsigned k = 0; k < 8; k++) {
            if (!(bitmap[byte] & (1u << k))) { continue; }
            uint32_t bit = byte * 8u + k;
            arc_pro_wire_type wt = resolver(obj->object_type, bit, user);
            if (wt == ARC_PRO_WT_UNKNOWN) {
                obj->outcome = ARC_PRO_UNKNOWN_BIT;
                obj->stopped_bit = bit;
                obj->stopped_wire_type = ARC_PRO_WT_UNKNOWN;
                goto done;
            }
            arc_pro_prop pr;
            arc_pro_outcome o = read_prop(&c, wt, bit, &pr);
            if (o != ARC_PRO_OK) {
                obj->outcome = o;
                obj->stopped_bit = bit;
                obj->stopped_wire_type = wt;
                goto done;
            }
            obj->props[obj->prop_count++] = pr;   /* bounded by ARC_PRO_MAX_PROPS */
            obj->last_decoded_bit = (int32_t)bit;
        }
    }
    obj->outcome = ARC_PRO_OK;

done:
    obj->end = c.pos;
    return arc_obj_outcome_code(obj->outcome);
}

int arc_obj_looks_like_header(const uint8_t *base, size_t len, size_t off)
{
    if (!base || off > len || len - off < 56) { return 0; }
    int32_t v = arc_rd_i32(base + off);
    /* Either accepted MOB/SEC version word begins a plausible object (B-075). */
    if (v != ARC_OBJ_VERSION_RETAIL && v != ARC_OBJ_VERSION_PRO) { return 0; }
    return arc_obj_bitmap_len(arc_rd_u32(base + off + 52)) != 0;
}
