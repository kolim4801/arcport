# SA-05 · MOB objects + SEC sectors (`.mob`, `.sec`) format

Facts-only spec (LEGAL §3) for M3 map loading (B-011 / B-040 co-op + the map/scene renderer).
Impl team builds the readers from this doc + the permissive sources; it never reads decompiler output,
`gamedata/rea/`, or arcanum-ce source.

**Sources & method**
- **ArcNET** (MIT, `Bia10/ArcNET`, same repo pinned & re-verified for SA-02/03/04, D-042): `Formats/SectorFormat.cs`,
  `Formats/SectorLightFlags.cs`, `Formats/MobFormat.cs`, `Formats/ObjectPropertyIo.cs`,
  `GameObjects/GameObjectHeader.cs`, `GameObjects/ObjectType.cs`, `GameObjects/ObjectFieldBitmapSize.cs`,
  `Core/Primitives/GameObjectGuid.cs`. **Impl may copy ArcNET code** (MIT) per D-004.
- **vleon1/Arkanum** (no licence → **facts only, no code copied**, D-004): `formats/map/sec.py`,
  `formats/map/sbf.py` and the wiki *Map files documentation* — prose + a Python reader that corroborates the
  `.sec` block order and the sector-key packing.
- **OpenTemple** (`GrognardsFromHell/OpenTemple`, ToEE — a **sibling Troika engine, not Arcanum**; facts only,
  cross-engine corroboration): `Core/Location/Location.cs`, `Core/Systems/MapSector/SectorLoc.cs`. Used only to
  corroborate the `LOCATION`/sector-key bit maths that ArcNET and vleon1 already show; any ToEE-only detail is
  flagged, not adopted.
- **iamkisly/ArcanumFileFormats** (GPL-3.0 → **read-for-facts only, never copied into `src/`**, D-004 / HANDOVER):
  `Maps/SectorIo.cs`, `Maps/Sector.cs` corroborate block order and sizes. Its `GetSectorLoc` is mathematically
  broken (§4.2) and is **not** used as a source for the key.
- **Observation of the user's binary** (Art. 5(3), facts): FINDINGS §3 engine modules `map`, `sector`,
  `object/obj/objlist`, `location`, `wallcheck`, `Anim`, `TimeEvent`; FINDINGS §4 extension refs
  (`.sec` 4, `.mob` 3) and the per-save `Save\Current\maps\%s\{Anim,TimeEvent}.dat` paths.
- **Not observed here:** no `.sec`/`.mob` bytes are on this box (`gamedata/` is git-ignored and
  executables-only). Every byte-level fact in §2–§6 comes from the permissive sources above, **not** from
  Ziji's maps, so each is marked **to verify on user data (Mac)** — the DATs and module maps live on the
  user's Mac (`~/arcanum-native-port-data/`). That validation is **deferred → B-061** (the §8 aggregate checks,
  aggregate stats only).
- All integers **little-endian**. Offsets below are 0-based within the **decompressed** stream (SA-01's
  VFS/zlib layer has already produced the plain bytes). The shared object codec is specified once in SA-04
  (`fmt-pro.md`); this doc defines the SEC container and the MOB wrapper around it.

## 0. How the pieces relate (one object codec, three containers)
Arcanum serialises every game object — prototypes, map objects and in-sector objects — with the **same
GameObjectHeader + bit-selected property list** documented in **SA-04 §2–§3** (`fmt-pro.md`). The three
containers differ only in the wrapper:

| Container | File | What it holds | `propCollectionItems`? |
|---|---|---|---|
| PRO (SA-04) | `proto\NNNNNN - name.pro` | one **prototype** (`protoId.oidType == -1`) | **absent** (prototype) |
| MOB (this doc §6) | `maps\<map>\...\*.mob` | one **instance** game object | **present** (instance) |
| SEC object list (§5) | inside `*.sec` | many instance objects | present, per object |

So §6 (MOB) and §5 (SEC objects) are both "the SA-04 object body, instance variant"; this doc does **not**
re-table the header/property/SAR layout — it points at SA-04 and records only the differences (instance vs
prototype, version value) and the SEC container that frames them.

## 1. SEC file layout (overview)
A `.sec` file is a fixed sequence of blocks with **no magic and no leading version**; a version/"extensiveness"
word sits *after* the roof block and gates the later blocks, and the **object count is the last 4 bytes of the
file**. Block order (ArcNET `SectorFormat.cs`; vleon1 `sec.py`; corroborated by ArcanumFileFormats `SectorIo`):

```
[ Light list        ]   §3.1   u32 count, then count × 48-byte light records
[ Tile array        ]   §3.2   4096 × u32  (64×64, row-major)
[ Roof block        ]   §3.3   u32 flag (+ 1024 B roof array when present)
[ version word      ]   §3.4   i32 in 0x00AA0000 .. 0x00AA0004
  [ tile scripts    ]   §3.5   (version ≥ 0xAA0001)
  [ sector script   ]   §3.6   (version ≥ 0xAA0002)
  [ townmap/sound   ]   §3.7   (version ≥ 0xAA0003)
  [ blocked bitmask ]   §3.8   (version ≥ 0xAA0004)  512 B = 4096 bits
[ object records    ]   §5     N × GameObject (SA-04 instance body)
[ object count N    ]   §5     i32 at EOF (file length − 4)
```

A reader loads a sector by: read lights → tiles → roofs → version word → the gated blocks → then seek to
`EOF-4`, read `N`, seek back to the end of the blocked-bitmask block, and parse `N` object records forward.

## 2. Sector grid and tile count
- A sector is **64 × 64 tiles = 4096 tiles** (ArcNET `TileCount = 4096`; vleon1 `"<4096I"`; OpenTemple
  `SectorSideSize = 64`, ToEE-corroboration). Tiles are **row-major**: tile `(tx, ty)` within the sector is
  index `ty*64 + tx`, `tx,ty ∈ 0..63`.
- A map's full tile grid is `LimitX × LimitY` tiles (SA-10 `map.prp`, typically 960×960 in shipping maps);
  the sector a tile falls in is `sectorX = tileX / 64`, `sectorY = tileY / 64` (integer divide = `>> 6`).
  Sector → origin tile: `tileX = sectorX*64`, `tileY = sectorY*64` (OpenTemple `Sector.cs`, ToEE; matches
  ArcNET `>> 6`). See SA-10 §4 for map assembly.

## 3. SEC blocks

### 3.1 Light list
`u32 count`, then `count` light records of **48 bytes** each (ArcNET `SectorLight`, `sizeof == 0x30`;
ArcanumFileFormats sums to 48; vleon1 `raw_format="48s"`). A stale vleon1 docstring says 24 B — the **48-byte**
record is the cross-source consensus; the size is still **to verify on user data (Mac)** (spike **MS-LIGHT**).

Per-light layout (ArcNET `SectorFormat.cs`, little-endian):
| Offset | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0x00 | 8 | i64 | `objHandle` | handle of the owning object; `-1` when the light is standalone |
| 0x08 | 8 | i64 | `tileLoc` | packed tile LOCATION; `X = low 32 bits`, `Y = high 32 bits` (§4.1) |
| 0x10 | 4 | i32 | `offsetX` | sub-tile X offset (pixels within the tile) |
| 0x14 | 4 | i32 | `offsetY` | sub-tile Y offset |
| 0x18 | 4 | u32 | `flags` | `SectorLightFlags`, §3.1.1 |
| 0x1C | 4 | u32 | `artId` | light animation art id (`tig_art_id`, see SA-02 §6 AID) |
| 0x20 | 1 | u8 | `r` | red |
| 0x21 | 1 | u8 | `b` | blue — note the stored order is **R, B, G** |
| 0x22 | 1 | u8 | `g` | green |
| 0x23 | 1 | — | `pad` | 1 byte struct padding (keep for byte-exact round-trip) |
| 0x24 | 4 | u32 | `tintColor` | packed tint (`tig_color`) |
| 0x28 | 4 | i32 | `palette` | palette index |
| 0x2C | 4 | i32 | `reserved` | 0 on disk (keep for round-trip) |

#### 3.1.1 `SectorLightFlags` (ArcNET `SectorLightFlags.cs`)
`None=0x00`, `Off=0x01`, `Dark=0x02`, `Animating=0x04`, `Indoor=0x08`, `Outdoor=0x10`. ArcanumFileFormats has
commented-out code hinting at **extended light variants** (particle-system / night blocks keyed on extra flag
bits `0x10`/`0x40`); that variant is absent from ArcNET and unconfirmed → spike **MS-LIGHT-EXT**. A reader that
only knows the 48-byte record must **count light bytes exactly** (`count × 48`) so a longer variant is caught
as a desync, not silently misread.

### 3.2 Tile array
`4096 × u32` (16384 bytes), row-major (§2). Each `u32` is the tile's ground/terrain descriptor (base art +
blend/variant/rotation/flags).
**ArcNET ArtId decode (B-097 / D-109):** The permissive reference ArcNET (MIT) decodes the tile `u32` as a tile ArtID
(type nibble bits 28..31 == 0, consistent with the B-061 observation that bit 30 is always zero). The sub-field layout
implemented in `src/art/tileaid.{c,h}` (libc-only) is:
- bits 28..31: `art_type` (must be 0 for tile)
- bits 22..27: `num1` (primary tile name index, 0..63) [UNVERIFIED]
- bits 16..21: `num2` (secondary tile name index, 0..63) [UNVERIFIED]
- bits 12..15: `raw_edge` (edge/transition index, 0..15) [UNVERIFIED]
- bits 9..11: `raw_frame` (variant/frame index, 0..7) [UNVERIFIED]
- bit 8: `tile_type` (0 = indoor, 1 = outdoor) [UNVERIFIED]
- bit 7: `flippable1` (primary tile flippable flag) [UNVERIFIED]
- bit 6: `flippable2` (secondary tile flippable flag) [UNVERIFIED]
- bits 1..5: `reserved_bits` (expected 0) [UNVERIFIED]
- bit 0: `mirrored` (horizontal flip/mirror flag) [UNVERIFIED]

**Real-install confirmation (D-110, §15.5):** across 8581120 tiles, 96.7% carry type nibble 0 and every one of them
has `reserved_bits == 0`; `num1`/`num2` stay within 0..30, inside the 52-entry name table (never out of range); 93.8% of
all tiles resolve to an existing tile `.art` and all 1198 distinct resolved arts parse. The layout above is therefore
confirmed for type-0 words. The remaining 3.3% of tile words carry type nibble **11** (Facade per `fmt-art.md` §6.2)
and are decoded via `arc_facade_aid_decode()` into facade sub-fields [UNVERIFIED] (MS-TILEFACADE, B-098).
The SEC reader keeps the raw `u32` per tile accessible; callers dispatch type 0 and type 11 using `arc_tile_resolve_key()` (`src/art/tileaid.h`).
SA-10 §3 covers how `terrain.tdf` chooses the base terrain for a tile when a `.sec` is absent.

### 3.3 Roof block (closed by B-109, MS-ROOF)
`u32 flag` with an **inverted sense**: `flag == 0` ⇒ roofs **are present** and a `256 × u32` (1024-byte) roof
array follows; `flag != 0` ⇒ no roof array (ArcNET `ReadRoofList` "empty == 0 means roofs present";
ArcanumFileFormats `SkipRoofList`). The 256 entries are a **16×16** roof grid (vleon1: "1024 bytes — 16 by 16
roofs").

**Roof cell word layout (settled by B-109 census [G]):**
Across all 202 roofed sectors (51,712 roof `u32` words):
- **Empty / open sky cell:** encoded as `0xFFFFFFFF` (`-1`). Exactly 42,973 cells (83.10%).
- **Populated roof tile:** encoded as a 32-bit ArtID with **type nibble 10 (`0xA`, Roof ArtID)** in bits 28..31.
  Exactly 8,739 cells (16.90%).
- **Other words:** exactly **0 cells** (0.00%).
There are 159 distinct `0xA...` roof ArtID words across retail sectors. `art\roof\roofname.mes` defines 16 roof
archetypes (keys 0..15), matching the 16 `.art` files present in `art\roof\`.

### 3.4 Version / extensiveness word
`i32`, valid only in **`0x00AA0000` .. `0x00AA0004`** (readers reject anything else). It is a monotone
"how many trailing blocks exist" gate, not a format revision of earlier blocks:
| Value | Name | Adds |
|---|---|---|
| 0x00AA0000 | NO_INFO | nothing beyond objects |
| 0x00AA0001 | TILE_SCRIPTS | §3.5 tile-script list |
| 0x00AA0002 | ALL_SCRIPTS | + §3.6 sector script |
| 0x00AA0003 | BASIC | + §3.7 townmap/sound block |
| 0x00AA0004 | FULL | + §3.8 blocked-tile bitmask |

### 3.5 Tile-script list (version ≥ 0xAA0001)
`i32 count`, then `count` nodes of **24 bytes** each. ArcNET `TileScriptListNode`: `u32 nodeFlags`,
`u32 tileId` (0..4095, the in-sector tile index of §2), `u32 scriptFlags`, `u32 scriptCounters`,
`i32 scriptNum`, `i32 next` (0 on disk). ArcanumFileFormats reads the same 24 bytes as six unnamed i32 —
size agrees.

### 3.6 Sector script (version ≥ 0xAA0002)
One **12-byte** `ObjectScript`: `scriptCounters` (4 B), `i32 flags`, `i32 scriptId` (ArcNET
`GameObjectScript.Read`; ArcanumFileFormats `ReadSectorScripts` with a worked hex example). All-zero ⇒ "no
sector script". This same 12-byte `ObjectScript` is the element of the SA-04 `ScriptArray` wire type.

### 3.7 Townmap / aptitude / light-scheme / sound (version ≥ 0xAA0003)
A run of `i32` fields (ArcNET): `townMapInfo` (nonzero ⇒ precache townmap art), `aptitudeAdjustment`
(**signed**, added to the global encounter aptitude), `lightSchemeIdx`, then a sound sub-block. ArcNET models
the sound sub-block as a 12-byte `SectorSoundList` = `u32 flags`, `i32 musicSchemeIdx` (−1 = none),
`i32 ambientSchemeIdx` (−1 = none); vleon1 reads `townmap, aptitude, lightScheme, NULL(=0), music, ambient`
as six `u32`. **The two readers net a different total size** for the 0xAA0003 block (Arcanum­FileFormats reads
3×i32 + a separate 12 B) → spike **MS-0003SIZE**: pin the exact byte count/field order of this block against a
real FULL sector before the reader relies on it.

### 3.8 Blocked-tile bitmask (version ≥ 0xAA0004)
**512 bytes = 128 × u32 = 4096 bits, one bit per tile**, index `i = ty*64 + tx` (§2); a **set bit = tile
blocked** (ArcNET `BlockMaskUints = 128`; ArcanumFileFormats reads 512 raw bytes). Test with
`(mask[i >> 5] & (1u << (i & 31))) != 0`. This per-tile passability grid is the only tile-level blocking in the
`.sec`; it is the input the co-op leash/pathing (D-040, `arc_coop_world.walkable`) and SA-13 LOS will consume.
It is **not** the engine's `wallcheck` (see §7).

## 4. Coordinates and keys (load-bearing)

### 4.1 Tile LOCATION (64-bit)
A tile coordinate is a 64-bit `LOCATION`: **`location = ((u64)Y << 32) | (u32)X`** — low 32 bits = X, high 32
bits = Y (ArcNET `tileLoc` decode `X = loc & 0xFFFFFFFF`, `Y = loc >> 32`; OpenTemple `Location.cs` `locx` =
bytes 0–3, `locy` = bytes 4–7, ToEE-corroboration). This is the encoding used by the §3.1 light `tileLoc`,
by the SA-04 `Location` property wire type (as two i32 X,Y), and by `map.jmp` jump points (SA-10). ToEE adds
`INCH_PER_TILE = sqrt(800) ≈ 28.284` for sub-tile world maths — recorded as cross-engine context, **not** an
Arcanum fact until confirmed.

### 4.2 Sector key (the `.sec` filename)
A sector file is named by the **decimal sector key** (ArcanumFileFormats builds `"{mapDir}/{sectorLoc}.sec"`).
The key packs the **sector-grid** coordinates (`sectorX = tileX >> 6`, `sectorY = tileY >> 6`, §2):

> `sectorKey = (sectorY << 26) | (sectorX & 0x3FFFFFF)` — a **26-bit X field**, Y above it.

Cross-source status (spike **MS-KEY** — the *shift* is agreed, the *width* and *input* are not):
- OpenTemple `SectorLoc.cs` (ToEE): pack `((u64)Y << 26) | (X & 0x3FFFFFF)`, unpack `X = v & 0x3FFFFFF`,
  `Y = v >> 26` — a 64-bit key over **sector** coords. ✅ shift 26, 26-bit X.
- vleon1 `sbf.py` (`map.sbf`, §6): packs `sectorX | (sectorY << 26)` into a **u64** — agrees on shift 26
  (its `0xFFF` unpack mask is an asymmetry/likely bug; the pack side and OpenTemple are authoritative).
- ArcNET `SectorFormat.GetSectorLoc(x,y)`: `(u32)(x>>6) | ((u32)(y>>6) << 26)` — same shift, but takes **tile**
  coords (does the `>>6` itself) and returns a **u32**. Its XML comment ("X bits 0–4, Y bits 5–9") contradicts
  its own code/tests; the **code is authoritative**, the comment is wrong.
- ArcanumFileFormats `Sector.GetSectorLoc` is `((u32)y<<26) & 0xFC | ((u32)x & 0xFC)` — **mathematically broken**
  (the masks self-cancel); **not a source for the key.**

So: treat the on-disk `.sec` filename as the packed **sector-grid** key `(sectorY << 26) | sectorX`; B-061
confirms the exact field width (32 vs 64 bit) and whether the filename uses sector-grid or full tile coords on
Ziji's maps before the loader hard-codes it.

## 5. SEC object list
After the gated blocks, the sector carries `N` serialised objects; **`N` (i32) is the last 4 bytes of the
file** (ArcNET `objlist_load` + vleon1 both `seek(-4, SEEK_END)`). Each object is a **SA-04 instance game
object** (§0, §6) — the same `GameObjectReader`/`MobFormat.Parse` path parses an in-sector object and a `.mob`.
Read `N` from EOF-4, then parse `N` objects forward from the end of §3.8.

Edge case (ArcNET observation on real sectors): object records are **not guaranteed tightly packed** — stray
padding bytes may sit between records, and ArcNET resynchronises by scanning forward to the next recognised
object version word. A robust reader validates each record's header version (§6) and, on a gap, resynchronises
rather than aborting the sector. Whether retail sectors actually contain such padding is **to verify on user
data (Mac)** (spike **MS-OBJPAD**).

## 6. MOB file + the instance object body
A `.mob` file is **one serialised game object, instance variant**. The body is exactly SA-04 §2–§3
(`GameObjectHeader` → bit-selected property values → SAR arrays), with these instance differences from a `.pro`:

| Field | `.pro` (SA-04) | `.mob` / SEC object (this doc) |
|---|---|---|
| `protoId.oidType` | `-1` (BLOCKED ⇒ IsPrototype) | **not** `-1` — references a prototype (type `1` A = proto number, or `2` GUID) |
| `propCollectionItems` (i16, after `objectType`) | **absent** (prototype) | **present** (2 bytes) — SA-04 §2 field 5 |
| field bitmap | fields the prototype defines | fields that **differ from the prototype**; unset bits inherit the proto value |

Prototype inheritance (ArcNET/ArcanumFileFormats `GameObjectReader`): resolve `protoId` against the loaded
prototype set (SA-04 / the proto VFS), then for every field bit **not** set inline, take the value from the
prototype. The reader therefore needs the prototype loaded to realise a full object; a bare MOB decode yields
only the overridden fields + the proto reference (sufficient for the §8 census; full realisation is the object
layer's job, SA-15/SA-16).

**Header version — corrected by B-061 (§13).** The earlier "retail objects are `0x08`; `0x00000077` is an
**arcanum-ce artefact** that must not appear" rule is **contradicted and withdrawn** for Ziji's installed set.
The B-061 real-install census measures:
- **SEC in-sector objects:** `version08=16643`, `ver77=318673` — i.e. **~95% of SEC objects are `0x77`**;
- **`.mob` files:** `ver77=12773`, `version08=0` — **every** `.mob` object is `0x77`.

This matches the PRO finding (B-054/D-056: the whole installed proto set is `0x77`, D-057 made the reader
accept it). The per-container object-version policy that accepts `0x08` only (D-053, m3/sec-mob-reader) rejects
`0x77` objects as `bad_header`, so the census reports **SEC `bad_header=323802`** and **MOB `bad_header=12773`
(100%)** — rejected `0x77` records reach no body; 11514 SEC `0x08` records reached body decoding. **The reader must accept `0x77`** for SEC/MOB objects exactly as PRO
now does (impl **B-075**), then re-run. vleon1's prose calls the field a 2-byte `ushort` (=119) while both code
readers read a **4-byte i32**; still **validate the full 4-byte little-endian value** (`0x00000077`), never
classify from the first byte (SA-04 §2/P4). **SEC/MOB must accept both full words `0x00000008` and
`0x00000077`**, rejecting other versions; retain the `0x08` fixtures and add `0x77` variants (B-075).
The census observes both SEC versions, so a `0x77`-only policy is unsupported. Whether vanilla vs
UAP/module maps differ by version stays open (B-061 §13 / B-068). Byte-truth → §8 check 2,
§13.

`mobile.md`/`mobile.mdy` "compact" object records (one OID in the body, the ObjectId supplied externally per
ArcNET `ReadCompact`) are a **save/dynamic-object** container, out of scope for plain `.mob`/`.sec` here; noted
for SA-17 (save format).

## 7. `wallcheck` (observed module, no file format found)
FINDINGS §3 lists a `wallcheck` engine module, but **no permissive source documents a `wallcheck` file or data
structure** (absent from ArcNET, ArcanumFileFormats, vleon1 and OpenTemple). What exists is:
- the §3.8 **blocked-tile bitmask** — per-tile passability in the sector (the pathing/leash input);
- **FacadeWalk / `facwalk`** (ArcNET `facwalk.*`) — per-facade walkability: a header
  `{terrain, outdoor, flippable, width, height, entryCount}` + per-cell `{x, y, walkable}` — facade
  passability, a separate concern;
- the `Wall` object type (§6, SA-04 type 0) with a `WallFlags` i32 — a game object, not an occlusion file.

So `wallcheck` in FINDINGS §3 is most likely the **runtime wall-occlusion/line-of-sight routine** (how walls
block movement and sight), not an on-disk format — it belongs to SA-13 (LOS/visibility, which also feeds the
co-op clamp, D-040/B-051) and is sourced from **observation under Proton**, not a file. Marked spike
**MS-WALLCHECK**: confirm it is behaviour-only (no `.wallcheck`-style asset) when SA-13 is specced.

## 8. UAP / HighRes differences
- The `.sec` and `.mob` **container formats are unchanged** by UAP 2.0.2 / HighRes 1.5. UAP adds/edits map
  content (new maps, placed objects, Race-Mod critters) as ordinary `.sec`/`.mob` holding ordinary SA-04 object
  bodies in ordinary DAT/PATCH archives and loose module dirs (SA-01). The HighRes 960×600 work is a UI/render
  concern (SA-11), not a map-format change.
- Object bodies reference UAP prototypes by `protoId` exactly as retail ones do; the extra UAP protos are
  resolved through the same VFS overlay (SA-01, later-wins) and SA-04 decoder — the MOB/SEC readers need no UAP
  special-case. Which maps/objects UAP adds = SA-20 territory.

## 9. VIM1S lean impl notes (per perf-budget.md, D-034)
- **Load a sector lazily, per visible sector.** A `.sec` is modest: fixed lights (`count×48`) + 16 KiB tiles +
  optional 1 KiB roofs + small script/sound blocks + 0.5 KiB blocked mask + the object list. Decode on demand
  when a sector enters the working set; **release it on map/sector transition** (the per-map working-set drop,
  D-034 / `arc_cache_trim`). Never preload all sectors of a 960×960 (= up to 15×15 = 225 sector) map.
- The **tile `u32` array and the 512-byte blocked mask are the hot, cache-friendly parts** — keep them as flat
  arrays (row-major, §2) for O(1) tile lookup by the renderer, pathing and the co-op leash (D-040). No per-tile
  heap; integer-only indexing (bit-identical across arches, D-026).
- **Object bodies are the variable, potentially large part.** Decode an object's overridden fields lazily;
  resolve the prototype from the resident proto set (SA-04 §7, ≈1358 small protos) rather than re-reading it per
  object. Decoded sprites go through the ART path + the decoded-art LRU (SA-02 §8, `artcache` B-043/D-047),
  keyed by AID — the MOB/SEC reader itself holds no art.
- Parsing is pure integer/byte work (no FPU) — cheap on the in-order A35. Bounds-check every block against the
  remaining bytes (object count at EOF, SAR lengths per SA-04 §3.1) and error cleanly on a short/garbled sector
  rather than over-reading.

## 10. Implementer acceptance tests (synthetic fixtures — no game data)
Author these byte buffers in a unit test; all values invented, derived only from §1–§6 (object bodies reuse the
SA-04 fixtures T-PRO-*). None require `.sec`/`.mob` bytes.

**T-SEC-1 — minimal NO_INFO sector, no lights, no roofs, no objects.**
`light count = 0` (4 B `00 00 00 00`); tile array = 4096 × `u32` (16384 B, any pattern, e.g. all `01 00 00 00`);
roof flag = `01 00 00 00` (non-zero ⇒ **no** roof array); version = `00 00 AA 00` (`0x00AA0000` NO_INFO);
object count at EOF = `00 00 00 00`. Expect: 0 lights, 4096 tiles parsed row-major, no roof array consumed,
version NO_INFO, 0 objects; stream fully consumed (header-to-count accounting exact).

**T-SEC-2 — one light, roofs present, FULL version, blocked mask.**
`light count = 1`, then one 48-byte record (`objHandle=-1`, `tileLoc = ((u64)3<<32)|5` ⇒ X=5,Y=3,
`flags=0x10` Outdoor, `artId`, `r,b,g`, rest 0); tile array (16384 B); roof flag = `00 00 00 00` ⇒ **1024-byte**
roof array follows; version = `04 00 AA 00` (`0x00AA0004` FULL); tile-script count `00 00 00 00`; sector script
12 B all-zero; the 0xAA0003 block (per the size pinned by MS-0003SIZE); blocked mask = 512 B with bit for tile
`i = 3*64 + 5 = 197` set (`mask[6] |= 1<<5`); object count `00 00 00 00`. Expect: 1 light decoded (X=5,Y=3,
Outdoor), roof array consumed (1024 B), all gated blocks read, tile 197 reports blocked, 0 objects.

**T-SEC-3 — object list + trailing count.**
Build a NO_INFO sector whose body after the version word is two SA-04 instance objects (reuse the T-PRO-1 body
but as **instances**: `protoId.oidType = 1` referencing a proto number, and `propCollectionItems` = `00 00`
present), then append `object count = 2` as the last 4 bytes. Expect: count read from EOF-4 = 2, both objects
parsed forward, each an instance (not a prototype), `propCollectionItems` present; no trailing bytes.

**T-SEC-4 — object resync over padding (MS-OBJPAD).**
As T-SEC-3 but insert 3 stray `00` bytes between the two object records. Expect: the reader detects the gap
(next bytes are not a recognised header version `0x08`), scans forward to the next valid version word, and still
yields 2 objects — asserting the resync path rather than aborting the sector.

**T-MOB-1 — instance `.mob` referencing a prototype.**
A single game object: `version = 08 00 00 00`; `protoId` = 24-byte ObjectID `oidType=1` (A) union int32 = 100
(proto #100); `objectId` = 24-byte ObjectID `oidType=2` (GUID); `objectType = 0` (Wall, u32);
`propCollectionItems = 00 00`; 12-byte bitmap with (say) bit 1 set (`obj_f_location`); body = a `Location`
(`01` present, `05 00 00 00`, `03 00 00 00` ⇒ X=5,Y=3). Expect: not a prototype, references proto #100,
`propCollectionItems` present (2 B), one overridden field (location X=5,Y=3), all other fields marked
inherit-from-proto; stream fully consumed.

**T-KEY-1 — sector key / tile-location round-trip (§4).**
Assert `location((5,3)) == ((u64)3<<32)|5` and that decoding gives X=5,Y=3. Assert `sectorKey` for tile
`(130, 70)` uses `sectorX=130>>6=2`, `sectorY=70>>6=1` ⇒ `(1<<26)|2`, and round-trips back to `(2,1)` with the
§4.2 formula. (Fixes only the agreed shift/row-major maths, **not** the still-open field width — MS-KEY.)

## 11. Aggregate checks to run on the user's Mac data (B-061)
Run on the Mac where the maps live (`~/arcanum-native-port-data/`, module `maps\<m>\` + the DAT archives) with a
throwaway `/tmp` script kept **outside the repo**; emit **only** the aggregates below (counts / histograms /
sizes) — never `.sec`/`.mob` bytes, tile values, text or object field data into git. Each check validates a
claim above.
1. **SEC block accounting** — for every `.sec`, assert the file parses as §1 and the byte accounting closes:
   `4 + lightCount*48 + 16384 + roof(0|4+1024) + 4 + gated-blocks + objectBodies + 4(count) == fileLen`
   (**expect 0 failures / 0 mismatches**). Reconciling the gated-block total resolves **MS-0003SIZE**. (§1,§3)
2. **Light record size** (resolves **MS-LIGHT**/**MS-LIGHT-EXT**) — confirm every light consumes exactly 48 B
   (i.e. `lightCount*48` lands on the tile array); histogram the `flags` byte; report any file that only closes
   with a non-48 record (candidate extended variant). No colour/position values.
3. **Tile `u32` histogram** (feeds **MS-TILEBITS**) — per-bit set-frequency across all 4096×fileCount tile
   words (bit popcount only, no tile values); flags which bit ranges are live vs always-zero, narrowing the
   sub-field layout. Report min/max distinct tile words per sector.
4. **Version-word histogram** — distribution over `0xAA0000..0xAA0004`; report any out-of-range word
   (**expect 0**). Tells us which gated blocks actually occur in retail maps.
5. **Roof presence** — count sectors with roofs (`flag==0`) vs without; confirms the inverted-flag sense (§3.3).
6. **Blocked-mask coverage** — per FULL sector, count blocked tiles (popcount of the 512-byte mask); sanity
   histogram (no mask dump). Feeds the pathing/leash + SA-13.
7. **Object count** — per sector, `N` from EOF-4; histogram; cross-check `N` equals the number of records the
   forward parse yields (detects **MS-OBJPAD** padding; report how many sectors needed a resync and the gap
   sizes — counts only).
8. **Object header census** (shared with B-054/SA-04 §9) — over all `.mob` + in-sector objects: histogram
   `version`, `objectType` (0..17), `protoId.oidType` (expect **not** −1 for instances), and presence of
   `propCollectionItems`. **B-061 result (§13):** version is overwhelmingly `0x00000077` (SEC 318673 `0x77` /
   16643 `0x08`; MOB 12773 `0x77` / 0 `0x08`) — the prior "expect `0x08`, flag `0x77`" is inverted; accept
   `0x77` (B-075). Report the set of `(objectType,bit)` unknown-bit stops (candidate SA-04 table gaps, P1) —
   counts/pairs only, no field data.
9. **Sector-key / filename** (resolves **MS-KEY**) — for a handful of known maps, cross-check each `.sec`
   filename's decimal key against the §4.2 packing of the sector's grid position (from `terrain.tdf`, SA-10);
   report whether the key is 32- or 64-bit-shaped and whether it packs sector-grid or tile coords. Filenames
   and arithmetic only — no bytes.

## 12. Spikes (unknowns + how to resolve)
| ID | Unknown | Method / status |
|---|---|---|
| MS-KEY | Exact sector-key field width (32 vs 64 bit) and whether the `.sec` filename packs sector-grid or tile coords; shift agreed at 26, X 26-bit | **Settled by B-061 (§13):** 2095/2095 filenames numeric and in-grid; **622 keys exceed `u32` ⇒ 64-bit key**; sector-grid coords, shift 26 confirmed (max sx=1754, sy=1889). The loader uses the §4.2 64-bit `(sectorY<<26)\|sectorX` packing. |
| MS-LIGHT | Per-light record size (48 B consensus vs vleon1's stale 24) | **Consistent with B-061:** 352 sectors / 2932 lights parse under the 48-B record (flags OFF=0 DARK=15 ANIM=0 INDOOR=20 OUTDOOR=783). Not a dedicated byte-accounting pass (object-version failures confound the whole-sector close) → re-confirm after B-075. |
| MS-LIGHT-EXT | Existence/trigger of extended (particle/night) light variants (ArcanumFileFormats commented-out only) | **B-075 re-run (§14):** 347 → **269** sectors with lights present fail accounting once objects parse — attribution to the cleared `0x77` rejection is **UNVERIFIED** while object-decoding failures still confound accounting; 269 residual remain extended-variant candidates. Per-sector breakdown → B-068. |
| MS-TILEBITS | Internal bit layout of the per-tile `u32` (base art vs blend/variant/rotation/flags) | **Decoded by B-097 (D-109):** ArcNET `ArtId.cs` layout implemented in `src/art/tileaid.{c,h}` (libc-only); `arcport-fmt census tilebits` aggregates field ranges, distributions, and art resolution across all `.sec` files. **Closed for type-0 words by D-110 (§15.5).** Type-11 (Facade) tile words remain open as MS-TILEFACADE. |
| MS-TILEFACADE | Layout and art resolution of tile words with type nibble 11 (3.3% of tiles), and the 474 distinct type-0 keys whose `.art` is absent | **Decoded by B-098 (D-111):** ArcNET `ArtId.cs` facade layout and alternate edge table / transition fallbacks implemented in `src/art/tileaid.{c,h}` (libc-only); `arcport-fmt census tilebits` extended with aggregate facade field ranges, key outcomes, art parse, type-0 missing reason classes, and fallback resolution. **Closed by D-112 (§15.6):** every facade word and every type-0 word resolves to an existing, parseable `.art` on the real install. |
| MS-ROOF | Meaning of a roof-array `u32` entry (art/height/fade) | **Closed by B-109 census [G] (§3.3, §15.7):** 202 roofed sectors (51,712 cells). Exactly 42,973 cells (83.10%) are `0xFFFFFFFF` (open sky / no roof); exactly 8,739 cells (16.90%) carry top nibble 10 (`0xA`, Roof ArtID); exactly 0 other cells. 159 distinct roof ArtID words; low 16 bits span 0..49,169, middle 12 bits 8..122; maps to 16 roof types in `art\roof\roofname.mes` and 16 `.art` files in `art\roof\`. |
| MS-0003SIZE | Exact byte count/field order of the 0xAA0003 townmap/sound block (ArcNET vs ArcanumFileFormats net size differ) | **Still NOT settled (B-075 re-run, §14):** with objects parsing the 24-B assumption closes 950 → **1058** of 1912 BASIC+ sectors (854 still fail). Per-sector accounting pin → B-068. |
| MS-OBJPAD | Do retail sectors contain inter-object padding (needing resync)? | **Still NOT settled (B-075 re-run, §14):** the `0x77` rejection is cleared, but object-decoding failures still confound accounting — `sectors_needing_resync` 970 → **964**, gap bytes 29.17M → **22.32M**; whether this is real inter-object padding needs the per-sector breakdown (B-068). |
| MS-WALLCHECK | Is FINDINGS §3 `wallcheck` a runtime occlusion routine (SA-13) or an on-disk asset? (no file found in any source) | Observe under Proton + spec in SA-13; confirm no `.wallcheck`-style file |

> **TODO (spec team) — for the B-011/B-040 impl.** Until MS-0003SIZE/MS-TILEBITS close (B-061; MS-KEY is settled, see the 64-bit helper note below), the SEC
> reader should: index tiles by file-order `i = ty*64+tx` with the raw `u32` kept opaque (expose a tile
> accessor, not decoded sub-fields); expose the 512-byte blocked mask as the pathing/leash input
> (`arc_coop_world.walkable`, D-040); count the 0xAA0003 block by closing the whole-file accounting (§11 check 1)
> rather than hard-coding its size; and treat the `.sec` filename key as the §4.2 sector-grid packing behind a
> single helper so a width/shape fix is one-line. Object bodies go through the SA-04 reader (B-009/D-044,
> instance variant) — no second object codec.
> **B-061 update:** the §4.2 sector-key helper is now confirmed **64-bit** (MS-KEY settled, §13); and the
> SA-04 object reader must **also accept version `0x77`** for the rejected records to reach body decoding
> (B-075). All MOB records were rejected; 11514 SEC `0x08` records already reached body decoding.

## 13. Byte-truth (B-061, real install) — SEC/MOB container parses; **object-version policy wrong**

Evidence: Mac real-install `arcport-fmt census` for SEC, MOB and map, retained outside git in the box's
`/workspace/arcanum-spike/b061/{sec,mob,map}.txt` (counts/histograms/popcounts only — no filenames, tile
values, text or object fields copied here). Map results are in SA-10 `fmt-terrain-map.md §11`; SEC/MOB below.

**SEC (`arcport-fmt census sec`, 2095 files):**

| Aspect | Aggregate observation | Consequence |
|---|---|---|
| container parse | `files=2095`, `parse_fail(trunc=0 bad_version=0 other=0)` | **All 2095 `.sec` parse at the container level** — block order, EOF-4 count and the version-word gate (§1–§3) hold. |
| version word (§3.4) | `NO_INFO=175, TILE_SCRIPTS=2, ALL_SCRIPTS=6, BASIC=183, FULL=1729`, `out_of_range=0` | All five `0xAA0000..4` values occur, FULL dominant; 0 out-of-range confirms the gate domain. |
| lights (§3.1) | `total=2932`, `sectors_with_lights=352`, min 1 / max 47; flags DARK=15 INDOOR=20 OUTDOOR=783 | 48-B record consistent (MS-LIGHT); flag histogram recorded. |
| tile bits (§3.2) | per-bit popcount over 2095×4096 tiles; **bit 30 always zero**, rest live | narrows MS-TILEBITS; full decode still needed. |
| roofs (§3.3) | `present=202`, `absent=1893` | confirms the inverted-flag sense. |
| blocked mask (§3.8) | FULL sectors `=1729`, `blocked_tiles_total=12046` | matches the FULL count; feeds pathing/LOS. |
| **object version (§6)** | SEC objects `version08=16643`, **`ver77=318673`** (instances=335091, prototypes=225); outcome **`bad_header=323802`**, `unknown_bit=7499`, `truncated=2260`, `invalid=822`, `ok=933` | **~95% of SEC objects are `0x77`**; the `0x08`-only policy (D-053) rejects them → `bad_header` dominates. `bad_header` comprises 318673 `0x77` rejections plus 5129 other header failures, consistent with the census's out-of-range `objectType` count (`bad=5129`); the shared codec also rejects invalid types. `unknown_bit=7499` are P1 candidate gaps among the 11514 `0x08` records that reached body decoding. |
| object accounting | sectors `accounting_ok=1113`, `bad=982` | roughly half of sectors fail whole-file accounting — **likely driven by the object-version rejection** (which would desync the object walk) rather than an independent block-size fault; **UNVERIFIED** until the B-075 re-run. |
| sector key (MS-KEY) | filenames `numeric=2095 non-numeric=0`; `32bit=1473 64bit=622`; `in-grid=2095 out-of-grid=0`; max(sx=1754, sy=1889) | **MS-KEY settled: 64-bit key**, sector-grid coords, shift 26 — 622 keys exceed `u32`. |

**MOB (`arcport-fmt census mob`, 12773 files):**

| Aspect | Aggregate observation | Consequence |
|---|---|---|
| version | **`ver77=12773`, `version08=0`** (instances=12773, objectType 0=12773) | **Every `.mob` object is `0x77`.** |
| outcome | **`bad_header=12773` (100%)**, all other outcomes 0; `not_clean=12773`, `trailing_nonzero=12773` | The `0x08`-only policy rejects **100%** of `.mob` at the version check; no body is parsed, so the whole file reads as trailing. |

**UNVERIFIED hypotheses & what B-061 settles:**
- **H-SEC-1 (confirmed direction) — the per-container object-version policy is wrong for this install.** SEC
  and MOB objects are overwhelmingly `0x77`, not `0x08`; the reader must accept `0x77` (B-075), mirroring the
  PRO fix (B-054/D-057). The SEC/MOB **container** layout itself is sound (2095/2095 parse). This is a reader
  policy fix, not a format change.
- **H-SEC-2 — the SEC object-accounting, MS-0003SIZE and MS-OBJPAD failures are mostly artefacts of the `0x77`
  rejection.** With every (or most) object rejected at the header, the object walk cannot advance, so the
  whole-file byte accounting fails and the resync counter inflates (970 sectors / 29.17M "gap" bytes). These
  are **not** reliable until the re-run with `0x77` accepted.

**Concrete next measurement (B-075 re-run, aggregate-only, Mac):** make the SA-04 object reader accept version
`0x77` (full 4-byte LE), re-run `census sec`/`census mob`, and re-read: (a) object outcomes — `bad_header`
should fall as `0x77` is accepted; 5129 other header failures still need investigation. Report the resulting `exact`/`trailing`/`unknown_bit` distribution and the P1 `(objectType,bit)`
gap set; (b) **MS-0003SIZE** — whole-sector accounting with objects parsing pins the 0xAA0003 block size;
(c) **MS-OBJPAD** — whether resync counts/gap bytes reflect real inter-object padding remains UNVERIFIED while object decoding fails;
(d) **MS-LIGHT-EXT** — whether any sector still fails light accounting once objects parse. Counts/histograms
only; never `.sec`/`.mob` bytes, tile values or object fields into git.

**Impl landed (B-075, PR branch `m3/b075-b076`, Role: impl).** The shared SA-04 object reader
(`src/fmt/object.c`, instance variant used by `.sec`/`.mob`) now accepts both full little-endian version
words `0x00000008` and `0x00000077`, validating all four bytes and rejecting any other version (mirroring the
PRO fix D-057). `arc_obj_looks_like_header` and the SEC object-list resync accept either word. `arcport-fmt
census sec/mob` now reports per-version counts, the object-body outcome distribution
(`exact`/`trailing`/`unknown_bit`/`truncated`/…) and the distinct `(objectType,bit)` first-stop gap set, so
MS-0003SIZE / MS-OBJPAD / MS-LIGHT-EXT can be re-measured. Synthetic `0x77` T-SEC/T-MOB fixtures + regressions
that fail on the old `0x08`-only code were added. The Mac census re-run that re-measures this is now folded in
at **§14**; **B-075 is done (census confirmed), but B-061 stays open** (unknown-bit resolver-coverage gap).

## 14. Byte-truth (B-075 re-run, real install) — version fix worked; object bodies now decode

Evidence: Mac real-install `arcport-fmt census sec`/`census mob` **re-run after the B-075 object `0x77`
acceptance** (PR #45 merged to main `3fe788d`); aggregate output retained outside git in the box's
`/workspace/arcanum-spike/b075/{sec,mob}.txt` (counts/histograms/popcounts only — no `.sec`/`.mob` bytes,
tile values, text or object fields copied here). Scope: the same **2095 `.sec`** and **12773 `.mob`**.

**SEC (`census sec`, 2095 files):**

| Aspect | B-061 (`0x08`-only, §13) | B-075 re-run (`0x77` accepted) | Consequence |
|---|---|---|---|
| object version | `version08=16643`, `ver77=318673` | `version08=13739`, `ver77=317895` | per-container `0x77` acceptance works; both versions occur, `0x77` dominant. |
| outcome | `bad_header=323802`, `ok=933`, `unknown_bit=7499`, `truncated=2260`, `invalid=822` | **`bad_header` 323802 → 2571**, **`ok` 933 → 83364**, `unknown_bit=242608`, `truncated=2268`, `invalid=823` | the version rejection cleared. The residual `bad_header=2571` = the out-of-range `objectType` records (`objectType … bad=2571`), **not** version. **83364 object bodies decode cleanly.** |
| object accounting | `accounting_ok=1113`, `bad=982` | **`accounting_ok=1221`**, `bad=874` (of 2095 sectors) | ~58% of sectors now close whole-file accounting with objects parsing. |
| unknown-bit gaps | `7499` (undifferentiated) | **`unknown_bit=242608` over 51 distinct `(objectType,bit)` first-stop gaps**, one gap dominant | now the leading unresolved outcome — see the resolver-coverage note. |

**MOB (`census mob`, 12773 files):**

| Aspect | B-061 (`0x08`-only, §13) | B-075 re-run (`0x77` accepted) | Consequence |
|---|---|---|---|
| version | `ver77=12773`, `version08=0` | `ver77=12773`, `version08=0` (unchanged) | every `.mob` object is `0x77`. |
| outcome | `bad_header=12773` (100%) | **`bad_header` 12773 → 0**, `ok=266`, **`unknown_bit=12507`**, `truncated=0`, `invalid=0` | every `.mob` object now reaches body decoding; none rejected at the version check. |
| objectType | `0=12773` (walk stuck at header) | real spread (types 2,5,6,7,8,9,10,11,12,13,14,16; `bad=0`) | body decode reveals the true instance object-type mix. |
| unknown-bit gaps | `0` (never reached) | **`unknown_bit=12507` over 54 distinct `(objectType,bit)` first-stop gaps**, one gap dominant | same shape as SEC/PRO. |

**Unknown-bit `(objectType,bit)` gap pattern (counts of distinct gaps per objectType — no field values):**
- **SEC** — 51 distinct gaps: objectType 0 → 24 bits, type 3 → 10, type 1 → 10, type 2 → 5, type 17 → 2.
  A single `(objectType,bit)` gap dominates (~78% of the 242608 stops).
- **MOB** — 54 distinct gaps: objectType 16 → 14 bits, type 2 → 7, type 13 → 6, type 14 → 5, type 8 → 4,
  types 5/6/7/9/11 → 3 each, type 10 → 2, type 12 → 1. One gap dominates the 12507 stops.

**Resolver-coverage link (UNVERIFIED).** The SEC and MOB unknown-bit stops are the **same shape as PRO check 6**
(`fmt-pro.md §11.1`: `unknown_bit=1430` over 26 `(objectType,bit)` pairs, bit 21 dominant) — all three
containers share the one SA-04 object codec and its `arc_pro_default_wire` resolver, which encodes only §4's
enumerated common bits + bit 4. The most plausible single cause is **incomplete resolver / per-type wire-type
coverage** (the SA-04 §4 / `fmt-pro.md` P1 table gap), reached now that bodies decode. This is **UNVERIFIED**:
a malformed bitmap stops identically and the cause is not established from the aggregate. Cross-check the gap
pairs against the approved ArcNET reference / known-good files before any table change (never extend from an
unknown-bit stop on untrusted input) → spike **B-082** (shared SA-04 object/PRO resolver coverage, with
`fmt-pro.md §11.1`).

**Confounded spikes re-measured (now that objects parse):**
- **MS-0003SIZE** — BASIC+ sectors 1912; `accounting_ok_with_24B` 950 → **1058**, failed 962 → **854**. The
  24-byte 0xAA0003 assumption closes more sectors once objects advance the walk, but 854 still fail — **not
  settled**; re-probe per-sector (B-068).
- **MS-OBJPAD** — `sectors_needing_resync` 970 → **964**, `total_gap_bytes` 29.17M → **22.32M**. Still large
  and still confounded by object-decoding failures (`unknown_bit=242608`). Whether rejected objects no
  longer dominate these gaps is **UNVERIFIED**; real inter-object padding needs the per-sector breakdown (B-068).
- **MS-LIGHT-EXT** — sectors failing accounting with lights present 347 → **269**. Fewer once objects parse,
  but attributing the decrease to the `0x77` rejection is **UNVERIFIED** while object-decoding failures
  still confound accounting; a residual 269 remain candidate
  extended-light variants (B-068).

**Gate:** B-075 targeted the object-version policy and it worked (SEC `bad_header` 323802→2571, MOB 12773→0;
SEC 83364 / MOB 266 bodies decode). **B-075 is done (census confirmed); B-061 is NOT closed** — the dominant
remaining outcome is the unknown-bit resolver-coverage gap (SEC 242608 / MOB 12507), and MS-0003SIZE /
MS-OBJPAD / MS-LIGHT-EXT still need the B-068 per-sector breakdown. The 2571 SEC `bad_header` are
out-of-range `objectType` records, not a version problem.

## 15. Byte-truth (B-082 re-run, real install) — SEC closed, MOB residual

Evidence: Mac real-install `arcport-fmt census sec`/`census mob` at main `8222b65` (D-094 resolver fold, PR #73);
aggregate output retained outside git in the box's `/workspace/arcanum-spike/b082/{sec,mob}.txt` (counts only).
Scope: the same **2095 `.sec`** and **12773 `.mob`**.

**SEC (2095 files):**

| Aspect | B-075 (§14) | B-082 re-run | Consequence |
|---|---|---|---|
| objects | declared 318341, discovered 331634 (failed/partial 248270) | declared 318341 = discovered **318341** (failed/partial **0**) | the over-count was misparsed object walks. |
| accounting | `accounting_ok=1221`, `bad=874` | **`accounting_ok=2095`, `bad=0`** | every sector closes whole-file accounting. |
| object version | `version08=13739`, `ver77=317895` | `version08=0`, **`ver77=318341`** | the `0x08` and out-of-range headers were misaligned reads; every SEC object is `0x77`. |
| objectType | `bad=2571` | `bad=0` (types 0/1/3/17 only) | the 2571 `bad_header` were misaligned reads, not real records. |
| outcome | `ok=83364`, `unknown_bit=242608`, `truncated=2268`, `invalid=823`, `bad_header=2571` | **`ok=318341`**, all others 0, 0 unknown-bit gaps | SEC instance bodies decode exactly with the D-094 table. |
| MS-0003SIZE | BASIC+ 1912, ok 1058, failed 854 | ok **1912**, failed **0** | the 24-byte `0xAA0003` record size is **confirmed** on this install. |
| MS-OBJPAD | 964 sectors, 22324351 gap bytes | **0 sectors, 0 gap bytes** | there is **no** inter-object padding; the gaps were decode failures. |
| MS-LIGHT-EXT | 269 candidate sectors | **0** | no extended-light variant; 48 B/light holds for all 352 lit sectors. |

Unchanged: MS-KEY, light totals/flags, tile-bit popcounts (MS-TILEBITS still undecoded), roofs (MS-ROOF meaning
undecoded), block mask.

**MOB (12773 files):**

| Aspect | B-075 (§14) | B-082 re-run | Consequence |
|---|---|---|---|
| outcome | `ok=266`, `unknown_bit=12507` (54 gaps) | **`ok=4416`**, **`trailing=8116`**, `truncated=95`, `invalid=146`, `unknown_bit=0`, `bad_header=0` | coverage complete; 65% of `.mob` objects still leave trailing bytes after the last set bit. |
| `not_clean` / `trailing_nonzero` | 12507 | 8357 | residual. |

**UNVERIFIED (→ B-091):** the MOB residual (8116 trailing + 95 truncated + 146 invalid) is on the only types `.mob` holds,
container/item/NPC (2, 5–14, 16), none of which appear in SEC; SEC types 0/1/3/17 decode exactly. Candidate causes: per-type wire
types for container/item/NPC bits that differ on this install, or data after the object body in `.mob` files. Needs the
per-type first-failure breakdown before any change.

**Gate:** B-061 SEC side is **closed** with measured facts (accounting 2095/2095, MS-0003SIZE / MS-OBJPAD /
MS-LIGHT-EXT settled). B-061 stays open only for MOB (B-091), MS-TILEBITS and MS-ROOF.

\n

### 15.1 B-091 probe results (real install, `census probe-objfail`, D-098)

Evidence: Mac real-install `arcport-fmt census probe-objfail` at main `03270d3` (PR #76, D-096); aggregates outside
git in the box's `/workspace/arcanum-spike/b091/objfail.txt` (counts only). Scope: 12773 `.mob` objects and 318341
SEC objects.

**SEC:** an independent recount gives `ok=318341`, all other outcomes 0 (types 0/1/3/17). This confirms §15.

**MOB by objectType:**

| Types | ok | trailing | truncated | invalid | Notes |
|---|---|---|---|---|---|
| 2 (container) | 916 | 0 | 0 | 0 | decodes exactly. |
| 5–14 (items) | 546 | 7518 | 0 | 0 | 7470 of 7518 trailing objects leave **16–31 B**; last decoded bit is 71 for 5980 and 97 for 1050. |
| 16 (NPC) | 2954 | 598 | 95 | 146 | first failures `(16,129,objectid)=81`, `(16,84,handle[])=79`, `(16,135,i64[])=67`, `(16,131,objectid)=12`, `(16,138,i64)=2`; trailing sizes spread from 1 B to 512+ B. |

`header_truncated=0` and `bad_header=0`: every MOB header and bitmap reads whole.

**UNVERIFIED hypotheses (→ B-091):**
- **H-MOB-1 (items):** item objects carry a near-constant 16–31 B block that the sparse reader does not consume.
  Either one item-region field has a wrong wire size in the D-094 table, or a fixed block follows the body. Because
  546 item objects decode exactly, it is tied to a field or bit, not to every `.mob` file. Next: an exact
  trailing-size histogram and the set bits of trailing vs ok items (the probe's `bit_set_by_outcome` already shows
  bits set only in non-ok items, e.g. type 5 bits 66–79 and 96–105).
- **H-MOB-2 (NPC):** NPC failures sit on the critter/NPC region (bits 84, 129, 131, 135, 138), so one or more
  wire types there (handle/objectid/i64 arrays) differ on this install. Pin them against ArcNET's typed NPC codec.

**Gate:** MOB still open under B-091: 0 unexplained non-ok outcomes, or named, reported exceptions.

### 15.2 B-093 extended probe results (real install, `census probe-objfail`, D-101)

Evidence: Mac real-install `arcport-fmt census probe-objfail` at main `9fae822` (PR #79, D-099: exact trailing sizes,
trailing by last bit, ok-vs-trailing set-bit patterns); aggregates outside git in the box's
`/workspace/arcanum-spike/b093/objfail.txt` (counts and bit indices only). The basic outcomes match §15.1 exactly
(MOB `ok=4416`, `trailing=8116`, `truncated=95`, `invalid=146` of 12773; SEC `ok=318341`; PRO unchanged, still on the
sparse reader, see `fmt-pro.md` §11.5).

**H-MOB-1 (items, types 5–14): refined.**

| Fact | Count |
|---|---|
| trailing items leaving **exactly 16 B** | 7470 of 7518 (types 6, 8–14: all; type 5: 1672 of 1700; type 7: 1413 of 1433) |
| other trailing sizes | 48 (type 5: 28 spread over 41–111 B; type 7: 20 over 41–94 B), all with last decoded bit ≥ 100 |
| 16 B remainder by last decoded bit | the same 16 B at every last bit it occurs at (71, 72, 75–77, 82, 96–99, 102–107, 114, 117); the 48 others stop at bits 100–104, 107, 114 |
| set-bit patterns shared by ok and trailing items | 12 patterns in the top-8 lists of types 5, 6, 7, 8, 9, 11, 14: 91 ok vs 4566 trailing objects |

**Consequence:** the 16 B remainder is **not** tied to a set bit or a field missing from the table. Items with the
same bitmap decode exactly or leave 16 B, so the size depends on a value inside the set fields, i.e. a
presence-prefixed or length-carrying field (int64, SAR, handle) whose real size differs from what the sparse reader
assumes. `fmt-pro.md` §11.5 found exactly this class of difference in protos (presence-prefixed handles, SAR slots
read as int32). Next spec step: apply the §11.5 wire classes (common 0..35 with bit 34 SAR; item 65 handle; 85–86 and
the per-item trailing arrays as SAR) to the sparse MOB walk and recount. The 48 larger remainders are on high item
bits (100+), the same bits §11.5 reclassified as SAR.

**H-MOB-2 (NPC, type 16): refined.**

- Trailing sizes are spread (1 B: 22; 4–7 B: 1; 16–31: 10; 32–63: 15; 64–127: 366; 128–255: 128; 256–511: 53; 512+:
  3); the largest single exact size is 73 B (126) then 114 B (114).
- No set-bit pattern appears in both the ok and the trailing top-8 lists (562 distinct ok, 258 distinct trailing).
- The first-failure bits (84 `handle[]`, 129 `objectid`, 131 `objectid`, 135 `i64[]`, 138 `i64`) are all on bits
  that `fmt-pro.md` §11.5 classes differently: 84 and 135 are SARs, 129 is a 4 B scalar, 131 is a presence-prefixed
  handle (1 B absent / 25 B present), 138 a presence-prefixed int64.

**Consequence:** H-MOB-2 is consistent with the D-094 NPC classes being wrong on this install in the same way as for
protos. Gate unchanged: MOB stays open under B-091 until a recount with the §11.5 classes in the sparse walk gives
0 unexplained non-ok outcomes. Container (916/916) and SEC stay exact.

### 15.3 MOB recount with the §11.5 wire classes (spec spike, real install, D-103)

Evidence: spec-side black-box spike on the Mac real install (scratch sparse decoder outside git; aggregates in the box's
`/workspace/arcanum-spike/mobre/`). Scope: the resolved **12773 `.mob`** objects (13013 archive entries over the module
DAT and its patches, 3 loose; the resolved count matches the census). Same header/bitmap walk as the port's sparse
reader (header, `propCollectionItems`, bitmap, then only the set bits in ascending order).

| Table | ok | other | Notes |
|---|---|---|---|
| D-094 (`arc_pro_default_wire`, the current reader) | 4416 | 8357 | `ok` matches §15 exactly; this checks the scratch walk. |
| `fmt-pro.md` §11.5 classes | 12671 | 102 | items 5–14 and container 2: all exact; 101 NPCs hit a presence byte that is not 0/1 at bit 90, 1 NPC trails 19 B. |
| §11.5 with critter **90 = scalar** and NPC **129 = presence-prefixed** | **12773** | **0** | every `.mob` object decodes exactly, by type: 2 (916), 5 (1736), 6 (425), 7 (1453), 8 (798), 9 (2145), 10 (180), 11 (97), 12 (2), 13 (136), 14 (1092), 16 (3793). |

How the residual was pinned: every single-bit class swap and every pair of swaps over the residual NPCs' set bits was
tried. The only pairs that make all 102 exact are critter bit 90 as a 4 B scalar plus NPC bit 129 as any
presence-prefixed class, and with that pair all 3793 NPC objects are exact. Bit 129 is absent (1 B) in all 92 MOB NPCs
that set it, so which presence-prefixed class it is cannot be told from this data; D-094's handle stays.

The same change keeps the dense proto result: with critter 90 scalar, NPC 129 handle and PC 130 SAR (the D-094 class)
the 1358 loose protos stay 1358/1358 exact. Protos cannot tell the two readings apart, because a 1 B absent int64 at 90
plus a 4 B scalar at 129 takes the same 5 B as a 4 B scalar at 90 plus a 1 B absent field at 129. MOB data decides it.
With critter 90 scalar alone the 11 PC protos fail, so PC 130 must stay a SAR. `fmt-pro.md` §11.5 is corrected to match.

What the MOB data exercises (objects with the bit set): item 65 handle 7691 (present handles take 25 B, the D-094 int64
read takes 9 B; this is the 16 B remainder of H-MOB-1), weapon 100–102 and armor 100–101 SARs 11–24 each, critter 90
106, NPC 84 SAR 1389, 135 SAR 458, handles 78–82/131/142 1–599, 88/137/138 int64 3793 each. No MOB object sets bit 34
or any common bit 36..63, so those classes are not tested by MOB (SEC sets none of them either, §15.2 `bit_set_by_outcome`).

SEC is unchanged: no SEC object (types 0/1/3/17) sets any bit whose wire size differs between D-094 and the corrected
table (from the §15.2 `bit_set_by_outcome` line), so SEC stays exact under either table.

**Consequence:** H-MOB-1 and H-MOB-2 are resolved: both were wrong wire classes in the shared D-094 table, not
container data. One corrected class table (§11.5 as amended) decodes protos densely and SEC/MOB sparsely, all exact.
Impl follow-up **B-095**: switch the shared sparse resolver to the corrected classes (presence-prefixed handles,
SAR slots, critter 90 scalar, item 65 handle) and fix the B-094 dense table for bits 90/129/130; then re-run
`census mob`/`probe-objfail` on the Mac. **Gate:** MOB is closed only by that census (`ok=12773`).

**B-094 note (D-104):** after the dense PRO reader merged (PR #82), the Mac `probe-objfail` gives `pro ok=1430`; MOB
(`ok=4416`, trailing 8116, truncated 95, invalid 146) and SEC (`ok=318341`) are unchanged, as expected until B-095.
With B-095 (D-105), the shared sparse reader (`src/fmt/object.c`) uses this corrected wire-class table unified with `arc_pro_dense_wire`.

**B-095 census (D-106, gate met):** Mac run of merged PR #84 (merge 3403f76): `census mob` files=12773, outcome
`ok=12773` (trailing 0, unknown_bit 0, truncated 0, invalid 0, bad_header 0), not_clean 0; `probe-objfail` mob
`ok=12773`, sec `ok=318341`, pro `ok=1430`, all failure histograms empty; `census pro` checks 1–9 0 failures, check 6
`exact=1430`. `probe-scrlink` now walks every object (pro 1430, mob 12773, sec 318341) with 0 stops before the
ScriptArray bit and 0 malformed arrays. MOB is closed: H-MOB-1/H-MOB-2 resolved in impl; no named exceptions.

### 15.4 Live map/object loading census (real install, `census mapload`, D-108)

Evidence: Mac run of merged PR #86 (head 084eafb, merge 5afbca3; the merged tree is identical) of
`arcport-fmt census mapload`. The aggregates are kept outside git in the box's `/workspace/arcanum-spike/b096/`
(4.9 s, 72 MB max RSS, 0 path hits in the output). This exercises the real pipeline end to end:
`arc_map_loader` open and transition, lazy sector views, the prototype registry and per-field inheritance.

| Aspect | Aggregate observation | Consequence |
|---|---|---|
| maps | `total=81 open_ok=81 open_fail=0`; dims set 81 (equal 79, differ 2, min 64, max 128000 per axis); terrain ready 81 | Every map directory under the maps root opens, and its `map.prp` and `terrain.tdf` are usable. |
| sectors | grid slots 4029302; `decoded=1681`, failed 0; the rest are absent slots (base terrain per SA-10 §3) | Every `.sec` under the maps root decodes through the live loader. |
| objects | 277258 (SEC 264526, MOB 12732); `header_invalid=0`, MOB read/parse failures 0 | Every map object reaches the field resolver. |
| proto refs | `resolved_ok=277258`; missing, error, GUID/packed and null refs are all 0; 904 distinct protos, all loaded, 0 cached misses | Every object's prototype resolves (B-064(c) closed on real data). |
| fields | 19749178 fields: inline 1216286, inherited 8469648, absent 10063244, `proto_missing=0 errors=0`; per type 0..17, types 4 and 15 have none | Per-field inheritance (instance value, else proto value) never fails. |
| transitions | 80; `baseline_violations=0`; peak resident sector bytes 24966778 | Each transition returns the cache to baseline (D-034/D-075). |
| coverage | under the maps root: prp 81, sec 1681, mob 12732 visited, 0 unvisited; outside the root: prp 47, sec 414, mob 41 (terrain sector sets and one non-playable template map); totals 128 / 2095 / 12773 | Every key is counted exactly once. The SEC object total in §15.2 (318341) also includes the sectors outside the maps root. |

**Consequence:** the map and object loading path is validated on the real install, with no named exceptions. The
remaining blockers for a real map render are spec items: the tile `u32` → art layout (**MS-TILEBITS**, §3.2) and the
ArtID packing (`fmt-art.md` §6, AID). They are next on B-097. (B-097 closed MS-TILEBITS for type-0 words, §15.5.)

### 15.5 Tile ArtID census (real install, `census tilebits`, D-110)

Evidence: Mac run of merged PR #88 (head aa44743, merge 850e391; the merged tree is identical) of
`arcport-fmt census tilebits`. The aggregates are kept outside git in the box's `/workspace/arcanum-spike/b097/`
(0.87 s, 27 MB max RSS, 0 path hits in the output).

| Aspect | Aggregate observation | Consequence |
|---|---|---|
| input | 2095 sectors, 8581120 tiles; sec read/parse failures 0; sectors without tiles 0 | Every `.sec` in the install is counted. |
| type nibble | 0: 8301814 (96.7%); 11: 279306 (3.3%); no other value | Tile slots hold tile ArtIDs or Facade ArtIDs only. |
| type-0 fields | `reserved_bits` 0 for all; `num1`, `num2` 0..30 (31 distinct each); `raw_edge` 0..14; `raw_frame` 0..7; `tile_type` outdoor 7690612 / indoor 611202; `mirrored` 330234 | The §3.2 layout holds; no stray bits. |
| name table | `tilename.mes` gives 52 entries: outdoor flippable 31, outdoor non-flippable 6, indoor flippable 2, indoor non-flippable 13; num out of range 0 | Every index addresses a real name. |
| art resolution | distinct words 31540: key_ok 1198, art_missing 474, type-11 29868. All tiles: key_ok 8049871 (93.8%), art_missing 251943 (2.9%) | Nearly all type-0 tiles resolve to a tile `.art`. The missing keys don't come from case (dedup is case-insensitive since fix1). |
| art parse | 1198 / 1198 resolved arts parse, 0 fail | Resolved tile art is renderable by the ART reader. |
| type-11 bits | bit 16 never set, bit 10 set 61 times; bits 25/26 set in about 86%/89%; the other bits vary widely | A distinct packing that is not the tile layout; needs the Facade ArtID layout (MS-TILEFACADE). |

**Consequence:** MS-TILEBITS is closed for type-0 words. Two things remain before a full ground render: the
Facade-in-tile words (MS-TILEFACADE) and the 474 missing type-0 keys (a key rule gap or a genuine fallback). Both are
B-098.

### 15.6 Tile and facade art resolution (real install, `census tilebits`, D-112)

Evidence: Mac run of merged PR #90 (head 0f7fcce, merge 9a02eec; the merged tree is identical) of
`arcport-fmt census tilebits`. The aggregates are kept outside git in the box's `/workspace/arcanum-spike/b098/`
(1.08 s, 28 MB max RSS, 0 path hits in the output).

| Aspect | Aggregate observation | Consequence |
|---|---|---|
| total | `resolved_all_tiles total=8581120 ok=8581120 missing=0` | Every SEC tile word on the install resolves to art. |
| facade table | `facadename.mes` gives 373 entries; words use 320 distinct numbers (0..372) | Facade numbers exceed 255, so the 9-bit number (bit 27 high bit) is required. |
| facade words | 279306 tiles / 29868 distinct words; keys 320 distinct, all exist; 320/320 arts parse | The facade layout (`fmt-art.md` §6.2) holds. |
| facade frames | frame index 0..637; art frame counts 1..639; `frame_ok=29868 frame_oob=0` | Bits 1..10 are the frame index inside the facade art. |
| facade tile type | outdoor 239994, indoor 39312 | Matches the bit-25 count seen in §15.5. |
| type-0 primary keys | 1672 distinct words: 1198 resolve directly; 474 do not, all mirrored outdoor transitions (edges 3: 175, 6: 168, 7: 65, 8: 66) | The primary key rule is exact for all non-mirrored and solid tiles. |
| type-0 fallback | all 474 (251943 tiles) resolve through the alternate-edge step (step 1); inverse-pair and base steps are never needed; 474 distinct fallback paths | The alternate-edge mapping is how mirrored transitions find their art. |
| tile art | 1198 tile arts parse, all with exactly 1 frame | `raw_frame` selects a file (the filename character), not a frame inside the art. |

**Consequence:** MS-TILEFACADE is closed. The ground layer of every map can be resolved to art. The next step is to draw
it: wire the resolver into the scene and renderer (B-099).

### 15.7 Roof and lighting census (real install, B-109)

Measurements performed on reference Mac install (`<modded>` = UAP 2.0.2 + HighRes 1.5). Aggregates outside git per LEGAL §3 & §6.

| Aspect | Aggregate observation | Consequence |
|---|---|---|
| roof sectors | `total=2095`, `with_roofs=202`, `absent_roofs=1893` | Exactly 202 sectors carry the inverted roof block (`flag == 0`). |
| roof cells | `total=51712` (202 × 256 cells): **`0xFFFFFFFF = 42973`** (83.10%), **`0xA... = 8739`** (16.90%), **`other = 0`** (0.00%) | **MS-ROOF closed:** a roof cell is strictly either empty (`0xFFFFFFFF`) or a 32-bit ArtID with type nibble 10 (`0xA`, Roof ArtID). Zero stray words. |
| roof top nibbles | `nibble 0xA (10): 8739` (100.0% of populated cells); `nibble 0xF (15): 42973` (empty cells); no other nibbles | Populated cells carry Roof ArtID type nibble 10 exclusively. |
| roof ArtIDs | 159 distinct `0xA...` words; low 16 bits span [0..49,169], middle 12 bits span [8..122] | Roof ArtID words resolve to roof art resources. |
| roof tables | `art\roof\roofname.mes` gives 16 entries (keys 0..15); exactly 16 `.art` files in `art\roof\` | Every roof type index maps to a defined archetype and existing art asset. |
| lighting schemes | `rules\lighting schemes.mes` gives 11 entries (keys 0..10) | Reference lighting scheme table bounds the scheme index space. |
| sector lights | across all 1,912 BASIC+ sectors: `lightSchemeIdx` in `[0..10]`, distinct count 4: `0: 1858`, `2: 43`, `9: 10`, `10: 1` | Every sector's `lightSchemeIdx` is strictly valid and bounded by `lighting schemes.mes`. |
