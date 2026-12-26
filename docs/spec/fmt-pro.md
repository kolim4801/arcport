# SA-04 · PRO: object prototype (`.pro`) format

Facts-only spec (LEGAL §3) for B-009. Impl builds the decoder from this doc + the permissive sources.

**Sources & method**
- **ArcNET** (MIT, `Bia10/ArcNET`, commit `baa7cb5` / `LICENSE` = MIT, pinned & re-verified via GitHub API 2026-10-30): `ProtoFormat.cs`,
  `GameObjects/GameObjectHeader.cs`, `GameObjects/ObjectType.cs`, `GameObjects/ObjectFieldBitmapSize.cs`,
  `Core/Primitives/GameObjectGuid.cs`, `Formats/ObjectPropertyIo.cs`,
  `Formats/ObjectPropertyWireTypeTables.cs`, `Formats/ObjectWireType.cs`. Impl may copy this MIT code (D-004).
  ArcNET cross-references the engine's `object_fields[]` table and a documented partial field table.
- **Observation of the user's binary** (facts): `Arcanum.exe` strings —
  `proto\%06d - %s.pro`, `proto\*.pro`, `Reading prototypes...` / `Reading prototypes completed.`,
  `Proto read: unknown flag %s` / `unknown spell %s` / `unknown stat %s` / `field with no data %s`,
  `Error: Invalid prototype in [%s]: set %d, entry %d, basic prototype %d`,
  `obj_f_prototype_handle`. VFS observation: loose `data/proto` = **1358** files (matches "1358 protos",
  spec-areas SA-04).
- **Real-install evidence:** B-054 ran `arcport-fmt census all` on the user's Mac with the PR #29
  build. Aggregate output is retained outside git at `/workspace/arcanum-spike/b054-all.txt` on the box;
  only counts/histograms are folded into §11 (D-056). No asset bytes were read here. The source-derived
  body rules in §2–§4 remain **UNVERIFIED** by a successful real-file decode; see the header-check blocker.
- All integers **little-endian**. Offsets are 0-based within the decompressed `.pro` stream (post-VFS/zlib).

## 1. What a `.pro` file is
One `.pro` file = one **object prototype** (a template an in-game object is instanced from). Files are named
`proto\%06d - %s.pro` (6-digit zero-padded proto number, `" - "`, name). There are **1358** base prototypes.
The format is the Arcanum serialized-game-object format: a fixed **header** followed by a variable list of
**properties** selected by a bitmap. A `.pro` is a **prototype** variant of the same structure used by
`.mob` map objects and by saved objects (SA-05 / SA-17).

```
[ GameObjectHeader ]
[ property values … ]   ← only the fields whose bit is set in the header bitmap, in bit order
```

## 2. GameObjectHeader (GameObjectHeader.cs)

| Order | Size | Type | Field | Notes |
|---|---|---|---|---|
| 1 | 4 | i32 | `version` | accept `0x00000077` (119): version histogram is 119:1430 in B-054; see §11 |
| 2 | 24 | ObjectID | `protoId` | §2.1; for a prototype its `oidType == -1` (BLOCKED) |
| 3 | 24 | ObjectID | `objectId` | the object/instance id |
| 4 | 4 | u32 | `objectType` | major category, §2.2 |
| 5 | 2 | i16 | `propCollectionItems` | **present only when NOT a prototype** — i.e. **absent in `.pro`** |
| 6 | N | u8[N] | `bitmap` | field-presence bitmap; `N` from `objectType` (§2.3) |

**Prototype rule:** in a `.pro`, `protoId.oidType == -1` ⇒ `IsPrototype`, so field 5 (`propCollectionItems`)
is **omitted**. This is the only structural difference from `.mob` (SA-05). The decoder reads property values
**only for the bits actually set** in the bitmap, in bit order (§3) — the set bits select which fields are
present, and a field whose value is not in the file must not be read. Whether a prototype in practice sets
*every* field bit for its type is **spike P6**; do not assume it (reading unset bits would over-read — e.g.
the T-PRO-1 fixture sets only bits 0 and 4 and provides exactly those two values).

Validate the full 4-byte little-endian `version`. B-054's real-install histogram is **119 (`0x00000077`):
1430 files**, with no other version observed. The reader must accept this version. The former claim that
`0x08` alone was retail and `0x77` was an arcanum-ce artefact is contradicted and withdrawn (D-056).
This census does not establish support for `0x08` or any other version, nor a vanilla-vs-UAP distinction.

### 2.1 ObjectID (24 bytes, `0x18`) — GameObjectGuid.cs

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x00 | 2 | i16 | `oidType` |
| 0x02 | 2 | i16 | `padding2` |
| 0x04 | 4 | i32 | `padding4` |
| 0x08 | 16 | union | `data` — one of: int64 handle / int32 `a` / TigGuid / packed P |

`oidType` values (`OID_TYPE_*`): `-2` HANDLE, `-1` BLOCKED (⇒ this slot *is* a prototype), `0` NULL,
`1` A (union's first int32 = proto number, little-endian), `2` GUID (union = 16-byte TigGuid),
`3` P (packed). TigGuid = Windows GUID byte layout: Data1 u32-LE, Data2 u16-LE, Data3 u16-LE, Data4 8 bytes.
Preserve all 24 bytes for byte-exact round-trips (the paddings are real on-disk bytes).

### 2.2 `objectType` (ObjectType.cs)

| Val | Type | | Val | Type | | Val | Type |
|---|---|---|---|---|---|---|---|
| 0 | Wall | | 6 | Ammo | | 12 | KeyRing |
| 1 | Portal | | 7 | Armor | | 13 | Written |
| 2 | Container | | 8 | Gold | | 14 | Generic |
| 3 | Scenery | | 9 | Food | | 15 | PC |
| 4 | Projectile | | 10 | Scroll | | 16 | NPC |
| 5 | Weapon | | 11 | Key | | 17 | Trap |

Reject values outside 0..17.

### 2.3 Bitmap length by type (ObjectFieldBitmapSize.cs)

| Bytes | Types |
|---|---|
| 12 | Wall, Portal, Container, Scenery, Projectile, Trap |
| 16 | Weapon, Ammo, Armor, Gold, Food, Scroll, Key, KeyRing, Written, Generic (all item types) |
| 20 | PC, NPC |

Bit `k` (byte `k/8`, LSB-first within each byte) set ⇒ field `k` is present and its value follows (§3). Read
**only set bits**; the bitmap records which fields the author wrote and must be preserved verbatim for
byte-exact write-back (whether a prototype sets every bit = spike P6, §2).

## 3. Property values (ObjectPropertyIo.cs + ObjectWireType.cs)
After the header, read fields in **ascending bit order** (byte 0 bit 0 first, then bit 1, …). For each set
bit, resolve its **wire type** from `(objectType, bitIndex)` (§4), then read exactly that many bytes:

| Wire type | On-disk encoding | Size |
|---|---|---|
| `Int32`, `Float` | 4 raw bytes | 4 |
| `Rgb24` | 3 raw bytes (B,G,R) | 3 |
| `ObjectId` | fixed ObjectID struct, **no presence prefix** | 24 |
| `Int64` | `presence:u8`; if `≠0` then 8 data bytes | 1 or 9 |
| `String` | `presence:u8`; if `≠0` then `len:i32` + `(len+1)` bytes (string + NUL) | 1, or 5+len+1 |
| array types¹ | **SAR** block, §3.1 | variable |

¹ array wire types: `Int32Array`, `UInt32Array`, `Int64Array`, `HandleArray` (element = 24-byte ObjectID),
`ScriptArray` (element = 12 bytes), `QuestArray`.

**Presence prefix:** `Int64`, `String`, and all array types start with a 1-byte presence flag; `0` ⇒ the
field is absent/empty and **no further bytes** are consumed (store the single `00`). Fixed scalars
(`Int32`/`Float`/`Rgb24`/`ObjectId`) have **no** presence byte.

### 3.1 SAR (SizeableArray) block
```
presence : u8            ; 0 ⇒ absent, stop (no more bytes)
size     : i32           ; element size in bytes
count    : i32           ; element count
bitsetId : i32           ; in-memory bitset id (ignored on read, preserved on write)
data     : size × count bytes
bitsetCnt: i32           ; number of 32-bit bitset words
bitset   : bitsetCnt × 4 bytes
```
So present-SAR size = `1 + 12 + size*count + 4 + bitsetCnt*4`. For `HandleArray`, `size` must equal 24
(ObjectID); for `ScriptArray`, element size 12. `size`, `count`, and `bitsetCnt` are signed `i32`: **reject
any negative value before** any multiplication or bounds check. Use `long` arithmetic for `size*count` and
`bitsetCnt*4` to avoid overflow, and bounds-check every length against the remaining bytes — a corrupt or
negative `size`/`count`/`bitsetCnt` must error cleanly, never over-read or desynchronise the parser.

## 4. The wire-type table (how a bit → a type)
The mapping `(objectType, bitIndex) → wireType` comes from the engine's `object_fields[]` and is reproduced
in ArcNET `ObjectPropertyWireTypeTables.cs`. Shape:
- **Common fields (bits 0..63)** are shared by all object types — the base `Object` fields. Examples from
  ArcNET's table: bit 0 `Int32`, bit 1 `Int64`, bits 2–3 `Float`, bit 5–7 `Int32Array`, bits 15–17
  `UInt32Array`, bit 30 `Int32Array`, bit 31 `ScriptArray`, bit 48 `String`, many `Int32`/`Float` scalars.
- **Per-type fields** continue past bit 63 (item types, critter/PC/NPC, etc.), defined per `objectType` in
  ArcNET `ByObjectType`. These extend the bitmap to 16 bytes (items, bits ≤127) or 20 bytes (PC/NPC,
  bits ≤159).
- The impl should **use ArcNET's table verbatim** (MIT) rather than re-deriving it. Treated here as a
  pointer; the full per-type table is not duplicated into this doc. Any bit not in the table ⇒ the parser
  **cannot know the size** and must **stop and surface a note** (ArcNET behaviour) rather than guess — this
  is the fail-safe for an incomplete table (**spike P1**: complete/verify the per-type table).

## 5. Parsing rules & edge cases
- Read fields strictly in bit order; the file has **no per-field length tags** for fixed scalars, so a single
  wrong wire type desynchronises everything after it — hence the "stop on unknown bit" rule (§4).
- `presence == 0` fields consume exactly 1 byte; never skip the byte.
- `String`: the engine writes `strlen()` as `len`, then `len+1` bytes including the NUL. A negative `len`
  is invalid → error.
- Bounds-check before every read; truncated/garbled data must raise a clean error (ArcNET pattern), letting
  the caller fall back. The exe carries the diagnostic strings `Proto read: field with no data %s` and
  `Invalid prototype in [%s]: set %d, entry %d, basic prototype %d` — these are **observations only**: the
  strings only establish that these messages exist in the binary; they do **not** establish that the
  retail engine reaches or uses an error-reporting path at runtime, nor that the original tolerates a
  malformed field, continues the load, or avoids crashing. Whether the original recovers (continues the batch) or aborts on a bad `.pro` is a **Proton
  spike (P2 cross-ref)** — observe it on Ziji's data (**to verify on user data (Mac)**). Independently of
  that, **our decoder policy** is to report per-proto and continue the batch.
- `Proto read: unknown flag/spell/stat %s` (exe): during proto load the engine validates certain field
  **tokens by name** against name tables (stat/spell/flag names, from `Rules\*.mes`). Whether this happens
  for the **binary `.pro`** or only a text import/editor path is unconfirmed → **spike P2**; the binary
  decoder in B-009 does not need name resolution, but the object layer (SA-15/SA-09) will.

## 6. UAP / HighRes differences
- The `.pro` **format is unchanged** by UAP 2.0.2. UAP adds prototypes (Race Mod critters, beta content)
  and **patches fields in existing prototypes** — ArcNET even models this as a `ProtoFieldPatch` /
  `PatchTargetFormat`. The added protos are ordinary `.pro` files (in the UAP archives / loose
  `data/proto`); patched protos are ordinary `.pro` with changed field values.
- D-008/D-021: all UAP data is read **as installed**; the decoder does not special-case UAP. Which protos
  UAP adds/patches (and the level-100 / race-mod deltas) = SA-20/SA-21 territory, not the decoder.
- The installed-set version histogram is **119 (`0x77`):1430** (§11). Accept it without attributing it to
  arcanum-ce; a separate vanilla/module comparison would be needed to establish version differences.

## 7. VIM1S lean impl notes
- **Lazy, cached protos:** load a `.pro` on first reference by proto number, decode once into a compact
  struct, cache it (there are only 1358 base protos; the parsed set is small and may stay resident, but keep
  it in the same byte-budget accounting as D-034). Never preload the whole `data/proto` set or a whole
  archive.
- Decoding is pure integer/byte work (no FPU except reading `Float` fields as raw 4 bytes) — fine on A35.
- Resolve from the VFS overlay (SA-01): a loose `data/proto\NNNNNN - *.pro` or a UAP archive copy shadows
  the base; resolve the path once, mmap the archive entry, inflate, decode.
- Keep the raw ObjectID/SAR bytes if the object layer needs byte-exact re-serialisation (saves, SA-17);
  otherwise decode to typed fields and drop the raw buffer to save RAM.

## 8. Implementer acceptance tests (synthetic fixtures — no game data)
Author these byte buffers in a unit test; all values invented, derived only from §2–§4.

**T-PRO-1 — minimal Wall prototype, two scalar fields.**
Header: `version=0x77` (4B, structural version from the B-054 histogram; remaining fixture values invented); `protoId` = 24-byte ObjectID with `oidType=-1` (BLOCKED) rest zero;
`objectId` = 24-byte ObjectID `oidType=1` (A) with union int32 = 100, rest zero; `objectType=0` (Wall, u32);
**no** `propCollectionItems` (prototype); `bitmap` = 12 bytes with bits 0 and 4 set (`0x11, 0x00, …`).
Both bits map to `Int32` (common table). Body: `0A 00 00 00` (field 0 = 10), `14 00 00 00` (field 4 = 20).
Expect: `IsPrototype == true`, type Wall, 12-byte bitmap, two `Int32` properties 4 bytes each, stream fully
consumed.

**T-PRO-2 — presence-prefixed String + absent Int64.**
Give an object type whose bit set includes a `String` bit and an `Int64` bit. Present String:
`01`(presence) `05 00 00 00`(len=5) `48 65 6C 6C 6F 00`("Hello\0") = 11 bytes. Absent Int64: `00`(presence)
= 1 byte. Assert String decodes to "Hello", Int64 reads as absent, and the reader advances exactly 12 bytes.

**T-PRO-3 — SAR array round-trip.**
An `Int32Array` field present: `01`(presence) `04 00 00 00`(size=4) `03 00 00 00`(count=3)
`00 00 00 00`(bitsetId) `01…0C`(3×4 = 12 data bytes) `01 00 00 00`(bitsetCnt=1) `FF FF FF FF`(4 bitset bytes).
Total = 1+12+12+4+4 = 33 bytes. Assert the reader consumes exactly 33 bytes and preserves all of them for
write-back; assert a corrupt `count = 0x7FFFFFFF` raises an error (no over-read).

**T-PRO-4 — bitmap length by type.**
Build headers for Wall (expect 12-byte bitmap), Weapon (16), NPC (20); assert `ObjectFieldBitmapSize`
picks the right length and that property reading starts immediately after the bitmap.

## 9. Aggregate checks to run on the user's Mac data (B-053)
Run on the Mac where the protos live (`~/arcanum-native-port-data/`, loose `data/proto` + the DAT archives)
with a throwaway `/tmp` script kept **outside the repo**; emit **only** the aggregates below — never `.pro`
bytes or field values into git. Each check validates a claim above.
1. **File count** — number of `.pro` files; confirm loose `data/proto` **== 1358** (§1) and report how many
   more the UAP archives add/override (§6).
2. **`version` field** (resolves **P4**) — read the **full 4-byte little-endian `i32`** and histogram the
   whole value across all `.pro` (do **not** classify from the first byte alone — e.g. `08 00 00 01` is not
   the accepted version); expect `0x00000077` for the B-054 installed set. Report any other value separately;
   no other version is validated by this census (§11).
3. **`objectType` histogram** — distribution over 0..17 (§2.2); report any value outside 0..17 (**expect 0**).
4. **Bitmap length vs type** — assert every file's bitmap length matches `ObjectFieldBitmapSize` for its
   `objectType` (12/16/20, §2.3); report mismatches (**expect 0**).
5. **Prototype rule** — assert `protoId.oidType == -1` (BLOCKED ⇒ `IsPrototype`) in every `.pro`, and that
   `propCollectionItems` is therefore absent (§2). Report exceptions.
6. **Decoder outcome census** (resolves **P1**) — decode every proto with ArcNET's wire-type table and report
   **every file** under separate counters: exact consume (0 trailing bytes); **trailing bytes** after a known
   field sequence; **unknown-bit stop**; **truncation** (ran out of input mid-field); **invalid length**
   (negative/oversized `len` or SAR `size`/`count`/`bitsetCnt`); and **other decode errors**. Each distinct
   `(objectType, bitIndex)` that stops is a **candidate gap** in the per-type table — report the set of such
   pairs (no field data). A malformed bitmap can set an unsupported bit and produce the same unknown-bit stop
   as a genuinely incomplete table, so these pairs are *not* confirmed gaps: cross-check each against known-good
   files or ArcNET before adding it to the per-type table (never extend the table straight from an unknown-bit
   stop on untrusted input). Note that the prototype path decodes densely per §11.5 (B-094/D-102), reading every field in bit order regardless of bitmap bits, while instance objects (MOB/SEC) retain the sparse bitmap walk.
7. **Field-presence counts** — per `(objectType, bitIndex)`, how many protos set that bit; sanity-checks the
   table shape and flags bits never seen (candidate table trimming).
8. **ObjectID paddings** (resolves **P3**) — distinct-value count / are-they-zero for `padding2`/`padding4`
   across all ObjectIDs; and histogram of `oidType` values actually used (NULL/A/GUID/P).
9. **Size distribution** — min/max/mean `.pro` file size (sizing the resident proto cache, §7).

## 10. Spikes

| ID | Unknown | Method |
|---|---|---|
| P1 | Complete & verify the full per-type `(objectType,bit)→wireType` table | B-082 re-run (§11.3, D-095): with ArcNET's full table folded in (D-094) **`unknown_bit` 1430 → 0** and SEC/MOB unknown-bit stops → 0. Table **coverage CLOSED**; per-bit wire types are confirmed for SEC instances (318341/318341 exact) but PRO bodies still fail (§11.3, P6) |
| P2 | Are stat/spell/flag **names** resolved for binary `.pro`, or only a text/editor path? | Binary name resolution and error paths remain **OPEN** (observe `Proto read: unknown …` under Proton with a crafted bad token) |
| P3 | Meaning of ObjectID `padding2`/`padding4` and the P (type 3) packed layout | B-068 probe aggregates (§11.2): on-disk structural padding invariant is **CLOSED** (`protoId` is 100% all-zero padding; `objectId` is 100% `padding2=0` with `padding4!=0` in 1430/1430 records). Packed-ID (type 3) layout and runtime semantic meaning of `padding4` remain **OPEN** (needs Proton observation / engine inspection) |
| P4 | Installed-set version census: 119 (`0x77`) across the installed set | B-068 probe (§11.2) confirms 100% of records are version 119 (`n=1430, min=119, max=119, mean=119.000, 119:1430, distinct=1`). **CLOSED** with measured facts |
| P5 | Body validation: PRO bodies reach the end of the bitmap but none consume exactly (§11.3) | **OPEN** → B-091: `exact=0`, `trailing=904`, `invalid_length=517`, `truncation=9` over 1430 |
| P6 | Does a prototype set **every** field bit for its type, or only the fields it defines? (§2 — decoder reads only set bits either way) | **Sparse-bitmap reading is refuted for PRO** (§11.3): reading only set bits leaves hundreds of trailing bytes. Spike evidence favours a **dense prototype body** (fields serialised regardless of the bitmap, ArcNET typed codec `IsFieldPresent(..., isPrototype)` = always true); the exact dense field list per type is **OPEN** → B-091 |

> **P1 cross-check — done (spec, B-082/D-093, 2026-10-31).** Every observed pair was checked against
> ArcNET `ObjectPropertyWireTypeTables.cs` (MIT, `Bia10/ArcNET` commit `baa7cb5`; resolution order = `Common`
> bits 0..63 first, then `ByObjectType[objectType]`, else stop): PRO 26/26 first-stop pairs (1430 stops),
> PRO 309/309 set-bit pairs (29261 observations, §11), SEC 51/51 first-stop pairs (242608 stops) and MOB
> 54/54 (12507 stops) (`fmt-mob-sec.md` §14) are **all mapped** in that table — 0 uncovered. So every
> current stop is explained by the port's partial default resolver (H-PRO-1 supported), not by a bit
> outside the reference. The per-wire-type reads in the shared codec (Int32/Float 4 B, Rgb24 3 B, ObjectId
> 24 B, Int64 presence u8 + 8 B, String presence u8 + i32 len + len+1 B incl. NUL, SAR presence u8 + 12-B
> header + size×count + i32 word count + words×4) match ArcNET `ObjectPropertyIo`. Still UNVERIFIED: wire
> types are confirmed only for **mapped** bits; correctness of each type on this `0x77` install is shown
> only by the post-fold re-run (`exact`/`trailing`/`truncation` outcomes), and malformed bitmaps remain
> possible for the out-of-range `objectType` SEC records. Impl: fold the full table into
> `arc_pro_default_wire` (B-082 impl), then re-run `census all/sec/mob`.

## 11. Byte-truth (B-054, real install)

Evidence: Mac, PR #29 build, `arcport-fmt census all`, retained outside git in the box's
`/workspace/arcanum-spike/b054-all.txt` (D-056). These are aggregate results for resolved VFS winners:
**1430 files**, **1358 loose copies**, **0 shadowed copies** in this run. This confirms the loose-file count
in §9 check 1; it does not establish that every loose file is a base prototype or measure all shadowed layers.

| Check | Aggregate observation | Consequence for the spec |
|---|---|---|
| 2, version | 119 (`0x77`):1430, one distinct version | Contradicts the former §2/§6 `0x08`-only rule; corrected above. |
| 3, type | 1430 header observations, all 18 categories in 0..17; 0 failures | Consistent with §2.2, but no successful body decode. |
| 4, bitmap size | 12 B:115, 16 B:799, 20 B:516; 0 failures | Consistent with §2.3's header sizing; body alignment remains unverified. |
| 5, prototype | 1430 classified as prototypes; 0 failures | Consistent with §2's classification; successful decoding with the omitted instance field is unverified. |
| 6, decoder outcomes | `bad_header=1430`; `exact=0`; trailing, unknown-bit, truncation, invalid-length and other outcomes all 0 | All files stop at the version check. Zero downstream errors means those paths were not reached. |
| 7, field presence | 29261 set-bit observations over 309 distinct `(objectType,bit)` pairs; 0 failures | Header/bitmap census only; does not validate field presence against body bytes or wire types (P1/P6 remain open). |
| 8, header ObjectIDs | 2860 observations; padding2: all 2860 zero (1 distinct value); padding4: 1430 of 2860 zero, 1430 non-zero, 1427 distinct values overall; 2 distinct ID types | Header statistics only; body ObjectIDs and padding semantics (P3) remain open. |
| 9, file sizes | 377–1080 B, mean 668.600 B over 1430 files | Measured sizes for cache budgeting; no validation of body consumption. |

**UNVERIFIED:** real-body field presence/absence, wire-type resolution and sizing (including presence
prefixes, strings and SAR arrays), body ObjectIDs, and exact consumption/trailing bytes. The only observed
decoder failure is the wrong header-version check; fixing it may expose further failures. No per-type table
completion or successful real-file parsing is claimed.

**Re-run (B-067, impl):** accept the full `0x00000077` version, then re-run §9 **checks 2–9** until there
are **0 unexplained failures**. Record every check-6 outcome, including unknown-bit stops, cross-check
candidate resolver gaps against the approved reference, and validate field presence, wire sizing and
trailing-byte handling before closing P1/P5/P6. B-068 retains the spec/oracle questions (P2/P3 and any
unresolved version/module differences); the successful census run itself is complete as B-054.

## 11.1 B-067 re-run (real install, post-D-057 version fix) — PRO **NOT closed**

Evidence: Mac real-install `arcport-fmt census all` **re-run after the D-057 PRO fix** (accept the full
little-endian `0x00000077`); aggregate output retained outside git in the box's
`/workspace/arcanum-spike/b067/all.txt` (counts/histograms only). Scope: the same **1430 resolved `.pro`**.

| Check | Aggregate observation (post-D-057) | Consequence for the spec |
|---|---|---|
| 1, file count | `files=1430`, `loose_copies=1358`, `shadowed_copies=0` | unchanged (§11). |
| 2, version | `119 (0x77):1430` | version fix accepts the installed set; **pass**. |
| 3, objectType | histogram over 0..17, `0 failures` | **pass**. |
| 4, bitmap size | `12 B:115, 16 B:799, 20 B:516`, `0 failures` | **pass**. |
| 5, prototype | `1:1430`, `0 failures` | **pass**. |
| 6, decoder outcomes | **`bad_header=0`** (was 1430); **`unknown_bit=1430`**; `exact=0`, `trailing=0`, `truncation=0`, `invalid_length=0`, `other=0`; **26 distinct `(objectType,bit)` first-stop pairs** | The version fix reached the body on all 1430 protos, but **every** proto now stops at an unknown bit — incomplete resolver coverage is an unverified hypothesis (P1/H-PRO-1); malformed bitmaps can produce the same stops. **Fail.** |
| 7, field presence | `29261` set-bit observations over **309** distinct `(objectType,bit)` pairs, `0 failures` | header/bitmap census only (set bits), not a body decode. |
| 8, header ObjectIDs | `2860` obs; `padding2` all zero; `padding4` 1430 non-zero / 1427 distinct; `oidType` {1:1430, 65535:1430} | header stats only; body ObjectIDs + packed-ID semantics (P3) still open. |
| 9, file sizes | `377–1080 B`, mean `668.6` | cache budgeting only. |

So D-057 did exactly what it targeted — **`bad_header` fell from 1430 to 0** — and checks 2–5/7–9 pass. The
remaining blocker is **check 6**: all 1430 protos stop at an unknown bit, so **B-067 is NOT closed for PRO**
(the gate is "checks 2–9 → 0 unexplained failures").

**UNVERIFIED hypotheses (spec-level):**
- **H-PRO-1 — incomplete per-type/common wire-type coverage may explain the 1430 fail-safe stops.** The resolver default (`arc_pro_default_wire`) encodes only §4's
  enumerated common bits + bit 4; real protos set many more bits. The decoder stops at the **first** unknown
  bit in ascending order, so the stop histogram lists each file's lowest unknown bit. The 26 distinct stop
  pairs are dominated by **bit 21** (seen across almost every `objectType`: e.g. type 7 ×251, type 16 by bit
  13 ×341 / bit 11 ×110 / bit 8 ×49, type 5 ×150, type 14 ×149, type 9 ×88, type 10 ×84), plus bits 18, 8,
  11, 12, 13. These are **candidate common/per-type fields missing from the resolver default** — and check 7
  independently shows the same bits (21, 22, 23, 26, 29, 32, 33, 64, 66, 68, 70, …) set across the corpus.
  Malformed bitmaps or header/bitmap-offset errors may also explain these stops (§9 check 6) — in the `arc_obj_parse` path nothing else is consumed before the first unknown bit; property-length or wire-type errors only affect later truncation/trailing outcomes. The census
  alone does not establish the cause or whether reader changes are needed; cross-checks remain pending.
- **H-PRO-2** — because the decoder halts at the first unknown bit, downstream outcomes (trailing/truncation/
  invalid-length) are **not yet observable**; they will only appear once the resolver table is completed and
  the parser runs past bit 21. No successful full-body decode or trailing-byte validation is claimed.

**Concrete next measurement (B-067 / P1 fold-in, aggregate-only):** cross-check each of the **26 check-6
first-stop `(objectType,bit)` pairs** and the **309 check-7 set `(objectType,bit)` pairs** against ArcNET
`ObjectPropertyWireTypeTables.cs` (and known-good files) — never extend the table straight from an
unknown-bit stop (a malformed bitmap stops identically, §9 check 6). Fold the **confirmed** per-type/common
entries into the P1 reference table, then re-run check 6. Record and resolve any newly exposed trailing,
truncation or other outcomes; the gate is **0 unexplained failures**, not an expectation that downstream
counters remain zero. Implementation follow-up stays in B-067/D-065; B-068 keeps the spec/oracle questions
(P2/P3).

### 11.2 B-068 probe results (real install, Mac census probe) — PRO probe aggregates

Evidence: Mac reference install `arcport-fmt census probe` run 2026-10-31 at main `026f847`; aggregate output retained outside git in `/workspace/arcanum-spike/b068/probe.txt` (counts/histograms only, no raw fields or filenames copied here). Scope: **1430 resolved `.pro` records**.

| Probe check | Aggregate observation | Consequence for the spec |
|---|---|---|
| Version census (resolves P4) | `records=1430`, `version`: `n=1430, min=119, max=119, mean=119.000, 119:1430, distinct=1` | 100% of all 1430 prototypes are version 119 (`0x00000077`). Zero records with version 8 (`0x08`) or any other version. **P4 is closed.** |
| ObjectID padding classes (resolves P3 structural invariant) | `total_oids=2860` (2 per record: `protoId` and `objectId`); `all_zero=1430`, `nonzero=1430` (`pad2_zero_pad4_nonzero=1430, pad2_nonzero_pad4_zero=0, both_nonzero=0`) | In every record, `protoId` has both `padding2==0` and `padding4==0` (all-zero). In every record, `objectId` has `padding2==0` and `padding4!=0` (`pad2_zero_pad4_nonzero=1430`). |
| Record pad class | `record_pad_class`: `(all_zero=0, proto_zero_obj_nonzero=1430, proto_nonzero=0, other=0)` | Exactly 1430/1430 records fall into the `proto_zero_obj_nonzero` class. |
| Version × pad class cross-tab | `version_x_pad_class`: `(119, proto_zero_obj_nonzero)=1430` | The version and padding class correlation is absolute (1430/1430). |

**P3 findings & remaining open items:**
- **Measured structural fact:** In on-disk prototype headers, `protoId` always carries all-zero padding (`padding2=0, padding4=0`), whereas `objectId` always carries `padding2=0` with a non-zero `padding4` value (1427 distinct values across 1430 records, B-054 §11). The on-disk padding class invariant is **CLOSED**.
- **UNVERIFIED interpretation:** The non-zero `objectId.padding4` values are candidate serialization artifacts (e.g. un-cleared in-memory pointers or handles from the original toolchain when saving object headers). Runtime semantics of `padding4` and packed-ID (type 3) layout remain **OPEN** (require Proton observation / engine inspection).

### 11.3 B-082 re-run (real install, post-D-094 resolver fold) — coverage closed, PRO bodies **NOT closed**

Evidence: Mac real-install `arcport-fmt census all` at main `8222b65` (PR #73 merged); aggregate output retained
outside git in the box's `/workspace/arcanum-spike/b082/all.txt` (counts/histograms only). Scope: the same
**1430 resolved `.pro`**. ART checks 1–9 are byte-identical to the D-072 run (no ART change).

| Check | B-067 (§11.1) | B-082 re-run | Consequence |
|---|---|---|---|
| 1–5, 7–9 | pass | pass, unchanged | header/bitmap facts unchanged. |
| 6, decoder outcomes | `unknown_bit=1430` over 26 first-stop pairs; all else 0 | **`unknown_bit=0`**, `exact=0`, **`trailing=904`**, **`invalid_length=517`**, **`truncation=9`**, `bad_header=0`, `other=0` | resolver coverage is complete (P1 coverage closed); every body now runs to the end of the bitmap or to a wire error, but **no proto consumes exactly**. **Fail.** |

**Spec spike (outside git, `/workspace/arcanum-spike/b091/`, 1358 loose `.pro`, aggregate only):**
- Reading only the **set** bitmap bits (current codec) reproduces the census shape: trailing remainders are large
  (hundreds of bytes per file), and the first wire failures sit on early array/script bits (bits 30/31/66),
  i.e. the reader is misaligned, not short of table entries.
- Reading **common bits 0..35 densely** (every field, ignoring the bitmap, using the D-094 wire types) parses
  cleanly in **1358/1358** files, and the remainder after bit 35 is a **single constant size per type** for every
  type with fixed per-type fields (12 of 18 types; item/critter types vary only with array payloads). This matches
  ArcNET's typed codec, where `ObjectBitmap.IsFieldPresent` is always true for prototypes and the common block ends
  at `PadI64As1` (bit 35) before the per-type fields.
- Reading bits 36..63 and the D-094 per-type wire table densely does **not** fit (type-region truncation), so the
  per-type dense field list and wire types for **prototypes** differ from the instance (`ObjectPropertyIo`) table.

**UNVERIFIED hypothesis H-PRO-3 (→ B-091):** a prototype body is **dense** — common fields 0..35 then the type's
own field list, each written regardless of the bitmap — and the per-type prototype field list/wire types must be
pinned against ArcNET's typed `Object<Type>.Read(..., isPrototype: true)` codecs before any impl change. Instances
(SEC/MOB) stay sparse (bitmap-driven). Gate unchanged: PRO check 6 → `exact=1430`, 0 unexplained failures.

### 11.4 B-091 probe results (real install, `census probe-objfail`, D-098)

Evidence: Mac real-install `arcport-fmt census probe-objfail` at main `03270d3` (PR #76, D-096); aggregate output
retained outside git in the box's `/workspace/arcanum-spike/b091/objfail.txt` (counts/histograms only). Scope: the
same **1430 resolved `.pro`** (current sparse, bitmap-driven reader).

| Aspect | Result | Consequence |
|---|---|---|
| outcomes | `ok=0`, `trailing=904`, `invalid=517`, `truncated=9`, `unknown_bit=0`, `bad_header=0`, `header_truncated=0` | matches §11.3 check 6; every header and bitmap reads whole. |
| outcome by objectType | `invalid`/`truncated` only on types 3 (2), 15 (16), 16 (491+9) and 17 (8); every other type is `trailing` | the failing types are the ones with SAR/script arrays early in the body. |
| first failure (type,bit,wire) | `(16,66,i32[])=269`, `(16,30,i32[])=215`, `(15,66,i32[])=16`, `(16,31,script[])=14`, `(17,31,script[])=8`, `(3,30,i32[])=2`, `(16,151,i32[])=2` | all 526 failures are on array/script (SAR) fields; no scalar field fails. |
| trailing size | **all 904** in the 256–511 B bucket, for every type | sparse reading leaves a large, similar remainder in every proto: the body is under-read, not over-read. |
| last decoded bit (trailing) | clusters per type (e.g. 29/64 for types 0–4, 76/82/96–98 for items, 116 for type 5) | the reader stops at the last set bit while hundreds of bytes remain. |

**Consequence:** the probe supports H-PRO-3 (§11.3): a misaligned sparse read lands on SAR headers (invalid length)
or runs out of set bits with a 256–511 B remainder. It does **not** yet pin the dense per-type list. Next spec step
(B-091 a): decode protos densely (common 0..35, then the type's fields in bit order) against ArcNET's typed
`isPrototype` codecs, type by type, starting with the types whose remainder after bit 35 is all zero (0, 1, 3, 4,
17; §11.3), then items and critters. Gate unchanged: check 6 `exact=1430`.

### 11.5 B-091 step (a): dense prototype layout pinned (spec spike, D-100)

Evidence: spec-side black-box spike on the Mac real install (scratch decoder outside git; aggregate counts kept in the
box's `/workspace/arcanum-spike/b091/`), cross-checked against ArcNET's typed `isPrototype` codecs (MIT, D-004/D-042;
`GameObject.Read` → per-type codecs, where a field is read when `isPrototype || bit set`). Scope: the **1358
loose-file `.pro`** on disk (all 18 objectTypes); the remaining 72 of the 1430 resolved protos come through archives
and were not in the spike, so the impl gate stays check 6 `exact=1430`.

**Result: 1358/1358 protos decode exactly (body consumed to the last byte, no trailing, no invalid presence byte)**
with the layout below. Per objectType (count, last field bit): 0 (8, 68), 1 (15, 71), 2 (38, 74), 3 (45, 69),
4 (1, 71), 5 (140, 122), 6 (4, 102), 7 (230, 107), 8 (1, 101), 9 (86, 100), 10 (84, 100), 11 (3, 100), 12 (1, 101),
13 (66, 103), 14 (135, 100), 15 (11, 152), 16 (482, 152), 17 (8, 68).

Layout (H-PRO-3, now pinned):

1. Header 56 B, then the property bitmap (12 B for types 0–4 and 17, 16 B for items 5–14, 20 B for 15/16), as in §11.3.
2. **Dense body:** every field is written whether or not its bitmap bit is set. The bitmap does **not** mark presence:
   of 7622 present int arrays only 2123 have their bit set, and all 1358 present uint arrays have it clear.
3. **Common block = bits 0..35 only**, in bit order. Bits 36..63 are **not written** in protos.
4. Then the objectType's own fields in bit order: types 0–4/17 from 64 to their last bit; items 64..86 then the
   item subtype from 96; critters 64..96 then PC/NPC 128..152. Nothing follows the last bit.

Wire classes (all little-endian):

| Class | Bytes | Notes |
|---|---|---|
| scalar | 4 | int32/flags; also bit 34's former "float" slot is **not** scalar (see below) |
| array (SAR) | 1 presence; if 1: elemSize i32, count i32, idx i32, `elemSize*count` data, word count i32, words | presence byte is only ever 0 or 1; elemSize was 4 in all 7622 present int arrays; word count was 2 in all of them |
| handle | 1 presence; if 1: 24 B id | **absent in all 5200** handle slots of protos |
| int64 | 1 presence; if 1: 8 B | absent in all 4666 slots |
| string | 1 presence; if 1: len i32, `len+1` B | present only in type 15 (11/11) |
| script array | SAR framing | present in 129, absent in 1229 |

Common 0..35 by class: 0 s, 1 int64, 2–4 s, 5–7 SAR, 8–14 s, 15–17 SAR, 18–29 s, 30 SAR, 31 script SAR, 32–33 s,
**34 SAR**, 35 int64.

Per-type classes (s = scalar, A = SAR, H = handle, L = int64, T = string):

| Type | Fields | Classes by bit |
|---|---|---|
| 0, 17 | 5 | 64–66 s, 67–68 A |
| 1 | 8 | 64–69 s, 70–71 A |
| 2 | 11 | 64–67 s, 68 A, 69–72 s, 73–74 A |
| 3 | 6 | 64 s, 65 H, 66–67 s, 68–69 A |
| 4 | 8 | 64–66 s, 67 H, 68–69 s, 70–71 A |
| items 5–14 (shared) | 23 | 64 s, 65 H, 66–84 s, 85–86 A |
| 5 | +27 | 96–99 s, 100–102 A, 103–120 s, 121–122 A |
| 6 | +7 | 96–100 s, 101–102 A |
| 7 | +12 | 96–99 s, 100–101 A, 102–105 s, 106–107 A |
| 8 | +6 | 96–99 s, 100–101 A |
| 9, 10, 11, 14 | +5 | 96–98 s, 99–100 A |
| 12 | +6 | 96 s, 97 A, 98–99 s, 100–101 A |
| 13 | +8 | 96–101 s, 102–103 A |
| critters 15/16 (shared) | 33 | 64–65 s, 66–69 A, 70–73 s, 74–75 A, 76 H, 77 s, 78–82 H, 83 s, 84 A, 85–86 s, 87 A, 88 L, 89–94 s, 95–96 A (90 corrected to s by D-103) |
| 15 | +25 | 128–129 s, 130 A (D-103), 131 A, 132–133 s, 134–138 A, 139 s, 140–143 A, 144 s, 145 T, 146 s, 147–148 A, 149–150 s, 151–152 A |
| 16 | +25 | 128 s, 129 H (D-103), 130 s, 131–132 H, 133–134 s, 135 A, 136 s, 137–138 L, 139–141 s, 142 H, 143–144 s, 145–147 A, 148–150 s, 151–152 A |

Differences from the D-094 table (`arc_pro_default_wire`, folded from ArcNET's `ObjectPropertyWireTypeTables.cs`):

- bit 34 is a SAR, not a 4 B float (the old reading over-reads the common block by 3 B when the array is absent);
- common 36..63 must be skipped for protos;
- wall/portal entries 69..95 (wall) and 72..95 (portal) do not exist (27 and 24 entries);
- the trailing array fields of each type (e.g. 68 for 0/17, 71 for 1/4, 74 for 2, 69 for 3, the item 86, the
  per-item last one or two bits, 100–102 weapon, 100/101 armor, 97 key ring) are SARs, not int32;
- handles are presence-prefixed (1 B absent / 25 B present), not a fixed 24 B id; scenery 65 and item 65 are handles;
- critters: 84, 87 and 96 are SARs; **90 is a 4 B scalar** (not an int64); NPC 135 a SAR; PC 141, 151 and 152 SARs.
  NPC 129 stays a (presence-prefixed) handle and PC 130 a SAR, as in D-094.
- **Correction (D-103, `fmt-mob-sec.md` §15.3):** this section first read NPC 129 and PC 130 as 4 B scalars and
  critter 90 as an int64. Dense protos cannot tell the two readings apart (both take 5 B in a row of absent fields) and
  both give 1358/1358 exact; the sparse MOB walk can, and only critter 90 scalar + NPC 129 presence-prefixed decodes all
  3793 MOB NPCs. The table above is the corrected one.

ArcNET's generic `ProtoFormat` (`ObjectPropertyIo.ReadProperties`, set bits only) is sparse like the current port
and fails on this install the same way; its typed codecs read protos densely but read pads naively and use a
count-prefixed script list, so the table above is the empirically pinned one.

**Consequence:** H-PRO-3 is confirmed for loose protos. Impl follow-up **B-094**: a dense prototype reader per this
section (new proto path; MOB/SEC keep the sparse bitmap reader), with synthetic fixtures for each class, then the
Mac census re-run to close check 6 (`exact=1430`, including the 72 archive protos).

### 11.6 Dense reader census (B-094 merged, D-104)

Mac census of the merged dense reader (PR #82, D-103 classes; aggregates in the box's `/workspace/arcanum-spike/b094/`,
no paths): `census pro` checks 1–9 report **0 failures**; **check 6 `exact=1430`**, `trailing=0`, `unknown_bit=0`,
`truncation=0`, `invalid_length=0`, `bad_header=0`, `other=0`, covering the 1358 loose and 72 archive protos. Checks 7–9
are unchanged (29261 set-bit observations; check 8 `n=2860` as before, i.e. no present body handle added an ObjectID
). `census probe-objfail` now walks `.pro` with the dense reader: `pro ok=1430` in every objectType.
**B-067 is closed for PRO** (gate "checks 2–9 → 0 unexplained failures" met). MOB/SEC are unchanged by B-094
(still the D-094 sparse table: MOB `ok=4416`, SEC `ok=318341`); MOB closes with B-095 (`fmt-mob-sec.md` §15.3).
