# SA-10 · Terrain + map assembly (`map.prp`, terrain `.tdf`, location, wallcheck)

Facts-only spec (LEGAL §3) for M2 map loading. Covers how a map is laid out on disk, how `map.prp` and the
terrain file describe it, how tile `LOCATION`s map to sectors (SA-05 `fmt-mob-sec.md`), and which files the VFS
opens to load a map. Impl builds the loader from this doc + the permissive sources; it never reads decompiler
output, `gamedata/rea/`, or arcanum-ce source.

**Sources & method**
- **ArcNET** (MIT, `Bia10/ArcNET`, same pinned repo as SA-02/03/04/05): `Formats/MapPropertiesFormat.cs`,
  `Formats/TerrainFormat.cs`, `Formats/SectorFormat.cs`, `Formats/JmpFormat.cs`, `Formats/FileFormat*.cs`,
  `Core/Location/*`, `Editor/ArcNET.Editor/EditorWorkspace.cs`. **Impl may copy ArcNET code** (MIT, D-004).
- **vleon1/Arkanum** (no licence → **facts only, no code**, D-004): wiki *Map files documentation* +
  `formats/map/{prp,tdf,sec,sbf}.py`. The fullest description of `terrain.tdf` sector pointers and the
  terrain-name table.
- **OpenTemple** (ToEE — **sibling Troika engine, not Arcanum**; cross-engine corroboration only):
  `Core/Location/Location.cs`, `Core/Systems/MapSector/{Sector,SectorLoc}.cs` for the `LOCATION`/sector-key maths.
- **iamkisly/ArcanumFileFormats** (GPL-3.0 → **read-for-facts only, never copied into `src/`**): has no `.prp`
  handling; used only to corroborate the sector side (SA-05).
- **Observation of the user's binary** (Art. 5(3), facts): FINDINGS §3 modules `map` (open/load/save/reset),
  `sector`, `location`, `wallcheck`; FINDINGS §4 — module data under `.\Modules\%s\`, `Rules\map.patch`,
  `Rules\*.mes` (incl. `MapList`), extension refs `.prp`, `.tdf`, `.jmp`, `.sec`, `.mob`, `.dif`,
  `WorldMap\WorldMap.mes`, and `Save\Current\maps\%s\{Anim,TimeEvent}.dat`.
- **Not observed here:** no map/terrain bytes are on this box. Every byte-level fact in §2–§4 comes from the
  permissive sources, **not** from Ziji's maps, and is marked **to verify on user data (Mac)** — deferred to
  **B-061** (§7 aggregate checks, aggregate stats only).
- All integers **little-endian**; offsets 0-based within the decompressed stream (post-SA-01 VFS/zlib).

## 1. Map directory layout & what the VFS opens
A playable map is a **directory** `modules\<module>\maps\<MapName>\` resolved through the SA-01 VFS overlay
(archives + `.PATCHn` + loose module dir, later-wins). The module's map set is enumerated from `Rules\MapList`
(a `.mes`, FINDINGS §4; SA-03). Inside a map directory the engine opens (vleon1 wiki; ArcNET
`FileFormatExtensions`/`EditorWorkspace`; FINDINGS §4 extensions):

| File | Format | Role | Spec |
|---|---|---|---|
| `terrain.tdf` | §3 | terrain grid: sector rows/cols + per-sector terrain pointers (the map's backbone) | this doc |
| `map.prp` | §2 | map properties (tile limits, base terrain type) — "mostly redundant" with `.tdf` | this doc |
| `<sectorKey>.sec` | SA-05 | one file per populated sector (64×64 tiles + objects); named by decimal sector key | SA-05 §4.2 |
| `*.mob` (`mobile\…`) | SA-05 | placed mobile objects (critters/items) persisted outside sectors | SA-05 §6 |
| `map.jmp` | §5 | jump points (tile `LOCATION` transitions) | §5 |
| `map.sbf` | §4.3 | blocked-sector list (world-map / off-limits sectors) | §4.3 |
| `startloc.txt`, `mapinfo.txt` | text | plaintext start location / map info | **unknown layout → spike TM-TEXT** |
| `scr\*.scr`, `*.dlg`, `*.dif` | SA-06/07 | scripts, dialogue, difficulty/diff data | out of scope here |

**Assembly order (from the sources):** load `terrain.tdf` (gives `sectorRows × sectorCols` and the per-sector
terrain pointer), then `map.prp` (tile limits / base type), then, as the camera needs them, load each
`<sectorKey>.sec` for populated sectors; for a sector with **no `.sec` file**, synthesise the ground from the
terrain pointer (§3; realised via `arc_map_terrain_tile` in PR #116 / D-138). `*.mob`, `map.jmp`, `map.sbf` load alongside. No permissive source has a single
"load-the-whole-folder" orchestrator — loading is **per-file, lazy** (which suits the VIM1S budget, §6).

## 2. `map.prp` (map properties) — 24 bytes
A flat 24-byte little-endian struct, **no magic, no version** (ArcNET `MapPropertiesFormat.cs`; vleon1
`prp.py` format string `"<IIQQ"` — the two agree exactly):

| Offset | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0x00 | 4 | u32 | `baseTerrainType` | base ground art/terrain type; ArcNET looks it up in `art\ground\ground.mes`, vleon1 maps it via `terrain\terrain.mes` (the 19-entry table, §3.2) |
| 0x04 | 4 | u32 | `stamp` | ArcNET names it `Unused`; vleon1 "some kind of computer stamp" — informational, may differ between machines; preserve verbatim |
| 0x08 | 8 | u64 | `limitX` | map width in **tiles** (vleon1 `tile_rows`); **Provisional:** `== sectorCols*64`, to verify before use (TM-PRPAXIS/B-068). ArcNET's "always 960" comment is **contradicted by B-061**: of 128 `map.prp`, **0 have `limit==960`** (§11); sizes vary. |
| 0x10 | 8 | u64 | `limitY` | map height in **tiles** (vleon1 `tile_cols`); **Provisional:** `== sectorRows*64`, to verify before use (TM-PRPAXIS/B-068). B-061: 96 maps have `limitX==limitY` (square), **32 differ** — so X and Y are genuinely distinct (TM-PRPAXIS). |

`map.prp` holds **no** start location, music/sound, or named flags — those live per-sector (SA-05 §3.7) or in
`startloc.txt`/`WorldMap.mes`. Because `limitX/Y` are redundant with `terrain.tdf` (§3), the loader should treat
`terrain.tdf` as authoritative for dimensions and `map.prp` as a cross-check (spike **TM-PRPAXIS**: confirm
which of `limitX/limitY` is the X vs Y extent and that the `tile_rows/tile_cols` naming lines up with
`sectorRows/sectorCols` — vleon1's row/col naming and ArcNET's `LimitX/Y` disagree on axis labels; B-061
check 1).

## 3. Terrain file (`terrain.tdf`)
The terrain file defines the **sector grid** and, per sector, which prebuilt terrain fills it when no explicit
`.sec` exists. **The two readers describe different header forms** — TM-TDFVER is closed by B-061 (§11):
both forms ship. Both are little-endian; retain both parser paths.

- **Base terrain sector tile fallback (`arc_map_terrain_tile`, PR #116 / D-138):**
  Per ArcNET `EditorWorkspace.cs:2185-2325`, when an unpopulated sector has no explicit `<sectorKey>.sec` file,
  `arc_map_terrain_tile()` resolves the sector's 16-bit `terrain.tdf` pointer via `terrain\terrain.mes` into its
  prebuilt base or transition sector file (`terrain\<name>\<offset>.sec`) and returns the 32-bit tile ArtID
  at `(tx & 63, ty & 63)`. This resolves ground tiles across unpopulated sectors without fallback artifacts.

### 3.1 vleon1 form (sentinel-double header + per-sector 16-bit pointers)
Header = four u64 (vleon1 `tdf.py`, `"<QQQQ"`):
| # | Field | Notes |
|---|---|---|
| 0 | `sectorPointersType` | a sentinel stored in 8 bytes: `0x3F8CCCCD` = **no pointers**, `0x3F99999A` = **simple**, `0x13F99999A` = **compressed** (these are float bit-patterns reused as mode sentinels) |
| 1 | `sectorRows` | sector grid height |
| 2 | `sectorCols` | sector grid width |
| 3 | `originalType` | base terrain type (cf. `map.prp.baseTerrainType`) |

Then a per-sector array of **16-bit `SectorPointer`** values: *simple* = a `u16[cols*rows]` (transposed);
*compressed* = per column a `u32` byte-length prefix + a zlib-compressed `u16` column; *no pointers* = none.

**`SectorPointer` 16-bit layout** (vleon1 wiki bit string `FFFFFTTTTTMMMMII`, LSB→MSB):
| Bits | Field | Meaning |
|---|---|---|
| 0–1 (2) | `index` | tile-set sub-index |
| 2–5 (4) | `mixedTerrainIndex` | blend/transition selector → `mixed_index_to_coordinates` table (0..14) giving a `(row, col, isInverse)` transition tile |
| 6–10 (5) | `toTerrainIndex` | destination terrain (0..18, §3.2) |
| 11–15 (5) | `fromTerrainIndex` | source terrain (0..18, §3.2) |

Access: `index = v & 3`, `mixed = (v>>2) & 0xF`, `to = (v>>6) & 0x1F`, `from = (v>>11) & 0x1F`.
`from`/`to` + `mixed` select a **transition/blend tile** between two terrain types; this is Arcanum's terrain
blending mechanism. When a sector has no `.sec`, the engine builds its ground from the pointer by selecting the
prebuilt sector art for `terrain\<name>` (see §3.2) with the indicated blend.

### 3.2 Terrain-name table (19 entries)
The 5-bit `from`/`to` indices address a **19-entry terrain-type table** loaded from `terrain\terrain.mes`
(inside `arcanum1.dat`; a `.mes`, SA-03) which maps index → terrain name → `terrain\<dir>\` directory
(ArcNET `terrain/terrain.mes`; vleon1 wiki):

`00` green grasslands · `01` swamps · `02` water · `03` plains · `04` forest · `05` desert island ·
`06` void plains · `07` broad leaf forest · `08` desert · `09` mountains · `10` elven forest · `11` deforested ·
`12` snowy plains · `13` tropical jungle · `14` void mountains · `15` scorched earth · `16` desert mountains ·
`17` snowy mountains · `18` tropical mountains.

Names are the vleon1/ArcNET labelling of the index order and are **to verify on user data (Mac)** against the
actual `terrain.mes` on Ziji's install (B-061); the loader reads the table from the file, it does not hard-code
names.

### 3.3 ArcNET form (float-version header + per-tile grid)
ArcNET `TerrainFormat.cs` reads a **different** 32-byte header gated on `Version == 1.2f`:
`float version; u32 flags (bit 0x1 = zlib row compression); i64 width; i64 height; i32 baseTerrainType;
i32 padding`, followed by a **per-tile** `u16[width*height]` grid (`Tiles[y*width+x]`), raw or row-by-row zlib.
ArcNET's `TerrainType` enum (0..18) is the author's labelling, independently matching §3.2's order.

**Reconcile (spike TM-TDFVER) — settled by B-061 (§11): both forms ship.** Of 128 `terrain.tdf` (0 parse
failures), **121 parse as the vleon1 per-sector form** (`noptr=1`, `simple=113`, `compressed=7`) and **7 as the
ArcNET per-tile `1.2f` form**; 0 unknown. So neither reader alone is sufficient — the loader **must keep both
paths** behind full-header and payload-bound validation. Raw ArcNET with `flags==0` has the same first
eight bytes as the vleon1 simple sentinel, so a prefix alone cannot select a parser. Validate dimensions,
lengths and payload bounds for each candidate; reject/report unresolved ambiguity. The census reports
routing for observed files, not uniqueness of the prefix. vleon1 (sentinel-double, per-sector pointers) is the common form; the ArcNET per-tile grid is a
minority variant (likely a tooling export) that still occurs in the installed set.

## 4. Map assembly: coordinates, sectors, limits
### 4.1 Tile `LOCATION` (64-bit) — shared with SA-05 §4.1
A tile coordinate is a 64-bit `LOCATION`: **`location = ((u64)Y << 32) | (u32)X`** (low 32 = X, high 32 = Y;
ArcNET + OpenTemple). Valid tiles span `X ∈ 0..limitX-1`, `Y ∈ 0..limitY-1` (§2). Sub-tile world maths in the
sibling ToEE engine use `INCH_PER_TILE = sqrt(800) ≈ 28.284` — cross-engine context only, not an Arcanum fact
until confirmed (spike TM-INCH).

### 4.2 Tile → sector, sector → tile — shared with SA-05 §2/§4.2
`sectorX = tileX >> 6`, `sectorY = tileY >> 6` (64 tiles/sector); `tileOriginX = sectorX << 6`, etc. The sector
file is named by the packed **sector-grid** key `sectorKey = (sectorY << 26) | (sectorX & 0x3FFFFFF)`
(SA-05 §4.2; exact field width is spike **MS-KEY** there). A map of `limitX × limitY` tiles therefore has
`⌈limitX/64⌉ × ⌈limitY/64⌉` sectors (e.g. 960×960 ⇒ 15×15 = 225 sectors), matching `sectorRows × sectorCols`
from `terrain.tdf` (§3).

### 4.3 `map.sbf` (blocked-sector list)
vleon1 `sbf.py`: `u32 count`, then `count × u64` packed sector keys (`sectorX | (sectorY << 26)`, §4.2 /
MS-KEY) — the set of sectors that are blocked / off the playable area (used by the world map and travel). A
whole-sector blocking layer, distinct from the per-tile blocked bitmask inside a `.sec` (SA-05 §3.8). (vleon1's
`0xFFF` unpack mask is a likely bug; the `<<26` pack side is authoritative, cross-checked by OpenTemple.)

## 5. `map.jmp` (jump points)
ArcNET `JmpFormat.cs` + `EditorWorkspace` (`maps\<MapName>\map.jmp`): a list of **jump/transition points** that
move the party between maps or locations. Each record carries a tile `LOCATION` (64-bit, §4.1) plus a target
(destination map + destination location) and an id/name. **B-061 (§11): the record is 32 bytes** — of 125
`map.jmp`, the only cleanly-divisible record size observed is **32 B** (1 distinct size); the *field layout
within* the 32 B is still unpinned → spike **TM-JMP** (B-061 follow-up / B-068: read a known `map.jmp`,
record the internal field order). The
map loader needs jump points for travel/portal transitions (SA-05 portals are objects; `map.jmp` is the
map-level transition table).

## 6. `wallcheck` (observed module; behaviour, not a file)
FINDINGS §3 lists a `wallcheck` engine module and §4 lists no `wallcheck` extension — and **no permissive source
documents a `wallcheck` file**. As in SA-05 §7, the on-disk passability data is the per-tile **blocked bitmask**
in each `.sec` (SA-05 §3.8) and the per-sector `map.sbf` (§4.3); `wallcheck` is most likely the **runtime
wall-occlusion / line-of-sight routine** (how wall objects and tile blocking combine to stop movement and sight),
which belongs to **SA-13 (LOS/visibility)** and is sourced from observation under Proton, not a format. Marked
spike **TM-WALLCHECK** (= SA-05 MS-WALLCHECK): confirm it is behaviour-only when SA-13 is specced. It feeds the
co-op visibility clamp (D-040/B-051).

## 7. VIM1S lean impl notes (per perf-budget.md, D-034)
- **Lazy, per-sector map load.** `terrain.tdf` + `map.prp` are tiny (header + a `sectorRows×sectorCols` pointer
  grid; ≤ a few KiB for a 15×15 map). Load them once at map open to size the grid; then stream `.sec` files for
  the sectors in/near the camera's working set (SA-05 §9) and **release them on map/sector transition**
  (`arc_cache_trim`, D-034). Never load all 225 sectors of a full map at once.
- A sector with **no `.sec`** is cheap: build its ground purely from the `terrain.tdf` pointer (§3) + the prebuilt
  `terrain\<name>` art (through the ART path + decoded-art LRU, SA-02 §8) — no per-sector file I/O, no heap.
- Keep the terrain pointer grid and `map.sbf` set as flat integer arrays for O(1) lookup by the renderer, pathing
  and the co-op leash; integer-only indexing is bit-identical across arches (D-026). Terrain decompression (zlib
  columns/rows, §3) reuses the system zlib already linked for the VFS (D-037) — no extra dep.
- Parsing is pure integer/byte work (no FPU except reading the `terrain.tdf` float version word as raw bytes) —
  cheap on the in-order A35. Bounds-check the pointer-grid length against the decompressed size and error cleanly
  on a short/garbled terrain file.

## 8. Implementer acceptance tests (synthetic fixtures — no game data)
Author these byte buffers in a unit test; all values invented, derived only from §2–§5. None require real map
bytes. (SEC/MOB object fixtures live in SA-05 §10.)

**T-PRP-1 — map.prp round-trip.**
24 bytes: `baseTerrainType = 03 00 00 00` (plains), `stamp = DE AD BE EF`, `limitX = C0 03 …` (`960` as u64),
`limitY = C0 03 …` (`960` as u64). Expect: the four fields decode exactly, `limitX==limitY==960`, and the struct
is exactly 24 bytes consumed. Assert `limitX == sectorCols*64` holds for `sectorCols=15`.

**T-TDF-1 — vleon1 simple terrain grid (§3.1).**
Header `"<QQQQ"`: `sectorPointersType = 0x3F99999A` (simple), `sectorRows = 2`, `sectorCols = 2`,
`originalType = 3`. Then a `u16[2*2]` pointer array; set one pointer `= encode(from=4 forest, to=8 desert,
mixed=5, index=1)` i.e. `v = (4<<11)|(8<<6)|(5<<2)|1`. Expect: grid is 2×2 sectors, the decoded pointer gives
`from=4, to=8, mixed=5, index=1` via the §3.1 masks; no compression path taken.

**T-TDF-2 — header-form detection (§3.3/TM-TDFVER).**
Use an invented raw ArcNET header: `version=1.2f` (LE `9A 99 99 3F`), `flags=0`,
`width=2`, `height=3`, `baseTerrainType=3`, `padding=0`, then six u16 tiles (44 B total).
Its first eight bytes equal the vleon1 simple sentinel, but that candidate would require 12 pointer bytes
after its 32-B header, matching length as well; therefore report ambiguity if both full candidates validate.
Exercise a valid vleon1 fixture too. Require full-header/payload validation, no prefix-only routing, and
an explicit ambiguity result when both candidates are valid.

**T-SBF-1 — blocked-sector list (§4.3).**
`count = 2`, then two `u64` keys for sectors `(2,1)` and `(0,0)`: `key(2,1) = (1<<26)|2`, `key(0,0) = 0`. Expect:
2 blocked sectors decoded, round-tripping to `(2,1)` and `(0,0)` with the §4.2 packing.

**T-LOC-1 — tile ↔ sector maths (§4.1/§4.2).**
Assert `location((5,3)) == ((u64)3<<32)|5` and decodes to X=5,Y=3; assert tile `(130,70)` → sector `(2,1)`
(`130>>6=2`, `70>>6=1`) → `sectorKey (1<<26)|2`; assert the number of sectors for a 960×960 map is 15×15=225.
(Fixes the agreed shift/divide maths, not the open MS-KEY field width.)

## 9. Aggregate checks to run on the user's Mac data (B-061)
Run on the Mac where the maps live (`~/arcanum-native-port-data/`, `modules\<m>\maps\<MapName>\` + the DAT
archives) with a throwaway `/tmp` script kept **outside the repo**; emit **only** aggregates (counts /
histograms / sizes) — never map bytes, tile values, names or object data into git. Each check validates a claim.
1. **`map.prp` parse + axis** (resolves **TM-PRPAXIS**) — for every `map.prp`, assert 24-byte parse;
   histogram `baseTerrainType` and `limitX`/`limitY`; branch by the map's `terrain.tdf` form: for **vleon1** maps confirm `limitX==sectorCols*64` and
   `limitY==sectorRows*64`; for **ArcNET `1.2f`** maps compare `limitX`/`limitY` with the header's tile
   `width`/`height` directly; both as provisional equations, also checking the swapped-axis relation
   on non-square maps to pin the mapping. Validate observed extents; do not require a fixed shipping size. No stamp values beyond distinct-count.
2. **`terrain.tdf` header form** (resolves **TM-TDFVER**) — per map, record which header shape parses (vleon1
   sentinel-double vs ArcNET `1.2f` float); histogram the `sectorPointersType` sentinels and `sectorRows/cols`.
   Report any map that parses as neither.
3. **Terrain-name table** — read `terrain\terrain.mes`; confirm **19** entries and that the index order matches
   §3.2 (names only from the file, reported as a count + a yes/no match, not reproduced wholesale).
4. **SectorPointer field ranges** — across all pointers, histogram `from`/`to` (expect ⊆ 0..18), `mixed`
   (expect ⊆ 0..14, the `mixed_index_to_coordinates` domain), `index` (0..3). Flags out-of-range values that
   would break §3.1.
5. **Sector coverage** — per map, count sectors with an explicit `<key>.sec` file vs those drawn only from the
   terrain pointer; cross-check the `.sec` filename keys against the §4.2 packing of their grid position
   (shared with **MS-KEY**, SA-05 §11 check 9). Filenames/arithmetic only.
6. **`map.sbf`** — per map, `count` + confirm each entry decodes as a valid in-grid sector key (§4.3); histogram
   how many sectors are blocked. No keys dumped beyond counts.
7. **`map.jmp`** (resolves **TM-JMP**) — read a few known `map.jmp`; record the per-record size and whether each
   record's `LOCATION` is in-grid and its target map resolves via `MapList`. Field layout + counts only.
8. **File inventory** — per map directory, the set of extensions present (`.tdf/.prp/.sec/.mob/.jmp/.sbf/.dif/
   .txt/.scr/.dlg`) and their counts; confirms §1 and surfaces `startloc.txt`/`mapinfo.txt` presence for
   **TM-TEXT** (counts only, no file contents).

## 10. Spikes (unknowns + how to resolve)

| ID | Unknown | Method / status |
|---|---|---|
| TM-TDFVER | `terrain.tdf` header form: vleon1 per-sector sentinel-double vs ArcNET per-tile `1.2f` float — which ships, or both variants? | **Settled by B-061 (§11): both ship** — 121 vleon1 (noptr 1 / simple 113 / compressed 7) + 7 ArcNET, 0 unknown, 0 parse-fail of 128. Keep both parse paths behind full-header/payload validation (§3.3). |
| TM-PRPAXIS | Which of `limitX/limitY` is the X vs Y extent; vleon1 `tile_rows/cols` vs ArcNET `LimitX/Y` axis-label mismatch | **Partly settled:** B-061 §11 check 1 — 128 `map.prp` parse; **0 have `limit==960`** (ArcNET's "always 960" withdrawn); 96 square / 32 non-square ⇒ X and Y are distinct. The exact X-vs-Y label still needs the per-map `limitX==sectorCols*64` cross-check vs `terrain.tdf` (B-068). |
| TM-JMP | `map.jmp` exact record size/field order (LOCATION + target map/loc + id) | **Record size settled: 32 B** (B-061, 125 files, 1 distinct size). Internal field order still open → read a known `map.jmp` (B-068). |
| TM-TEXT | `startloc.txt` / `mapinfo.txt` layout (plaintext, undocumented) | B-061 §11: **82 `startloc.txt` + 82 `mapinfo.txt`** present; layouts still undocumented → read on the Mac (B-068). |
| TM-WALLCHECK | Is FINDINGS §3 `wallcheck` a runtime occlusion/LOS routine (SA-13) or an on-disk asset? (= SA-05 MS-WALLCHECK; no file found in any source) | Observe under Proton; spec in SA-13; confirm no `.wallcheck`-style file |
| TM-INCH | ToEE `INCH_PER_TILE = sqrt(800)` — does Arcanum use the same sub-tile world scale? | Observe movement/pixels-per-tile under Proton (B-055 scroll capture cross-ref) |

> **TODO (spec team) — for the M2 map-load impl.** Until TM-PRPAXIS closes (B-068; TM-TDFVER is closed): load `terrain.tdf`
> by validating full candidate headers and payload bounds (§3.3) and keep both the per-sector-pointer and
> per-tile-grid paths; treat `terrain.tdf` as authoritative for `sectorRows×sectorCols` and cross-check
> `map.prp.limitX/Y` rather than trusting one axis label; read the 19-entry terrain-name table from
> `terrain\terrain.mes` (don't hard-code names); and reuse the SA-05 §4.2 sector-key helper (MS-KEY) for `.sec`
> filenames and `map.sbf` entries so a width/shape fix is one-line. Sector contents + objects are SA-05; the
> runtime `wallcheck`/LOS is SA-13.
> **B-061 update (§11):** TM-TDFVER is settled (both forms ship — keep both paths); the "always 960" `map.prp`
> assumption is withdrawn (0 of 128 maps), so size the grid from `terrain.tdf`, never a hard-coded 960.

## 11. Byte-truth (B-061, real install) — map files parse; "always 960" withdrawn

Evidence: Mac real-install `arcport-fmt census map`, retained outside git in the box's
`/workspace/arcanum-spike/b061/map.txt` (counts/histograms only — no map bytes, tile values, names or object
data copied here). SEC/MOB results are in SA-05 `fmt-mob-sec.md §13`.

| File | Aggregate observation | Consequence for the spec |
|---|---|---|
| `map.prp` (§2) | `files=128`, `parsed=128`, **`limit960=0`**; `limitX==limitY` for 96, **differ for 32** | 24-B struct parses everywhere; **ArcNET's "always 960" is wrong for this install** (0 maps); X and Y are distinct extents (TM-PRPAXIS narrowed). |
| `terrain.tdf` (§3) | `files=128`, `parse_fail=0`; **vleon1=121** (noptr 1 / simple 113 / compressed 7), **arcnet=7**, unknown=0 | **TM-TDFVER settled — both forms ship**; keep both parse paths behind full-header/payload validation (§3.3). |
| `map.sbf` (§4.3) | `files=1`, `blocked_sectors_total=73` | the whole-sector block list is **rare** (≈world-map only); 73 blocked sectors in the one present. |
| `map.jmp` (§5) | `files=125`, record size **32 B** (1 distinct) | **TM-JMP record size = 32 B**; internal field order still open (B-068). |
| `startloc.txt` / `mapinfo.txt` | **82 / 82** present | TM-TEXT: presence confirmed; plaintext layout still undocumented (B-068). |

**UNVERIFIED / next measurement:** the exact `limitX`-vs-`limitY` axis label (TM-PRPAXIS) still needs the
per-map cross-check against each map's `terrain.tdf` (vleon1: `limitX==sectorCols*64` / `limitY==sectorRows*64`;
ArcNET `1.2f`: `limitX`/`limitY` vs header `width`/`height`); the `map.jmp` 32-B internal field order and the `startloc.txt`/`mapinfo.txt` text layout need a known
file read on the Mac — all B-068, aggregate/field-layout facts only, never map bytes or names into git.
