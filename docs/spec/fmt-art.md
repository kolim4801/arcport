# SA-02 · ART: sprite / animation (`.art`) format

Facts-only spec (LEGAL §3) for B-009. Impl team builds the decoder from this doc + the permissive
sources below; it never reads decompiler output or `gamedata/rea/`.

**Sources & method**
- **ArcNET** (MIT, `Bia10/ArcNET`, commit `baa7cb5` / `LICENSE` = MIT, pinned & re-verified via GitHub API 2026-10-30): `ArtFormat.cs`,
  `ArtFlags.cs`, `Core/Primitives/ArtId.cs`. ArcNET's own comments cite the `ArtConverter`
  `artconverter.cpp` reference for pixel order and the two palette-sample arrays. **Impl may copy ArcNET code**
  (MIT) per D-004; OpenArcanum artviewer (MIT) is an equivalent code source for ART.
- **Observation of the user's binary** (Art. 5(3), facts): string table of `Arcanum.exe` (UAP+HighRes) —
  `%s.art`, the `art\...` path templates, `Art Number and Palette`, `Palette: %d`,
  `TAB_PALETTE_MASK / _ORIGINAL / _OVERRIDE`, `Unknown BPP in tig_palette_init()`,
  `ART LOAD FAILURE!!! Trying to load badart.art`. FINDINGS §3 (`tig_art`, `tig_palette` BPP-aware).
- **Real-install evidence:** B-054 ran `arcport-fmt census all` on the user's Mac with the PR #29
  build. Aggregate output stays outside git at `/workspace/arcanum-spike/b054-all.txt` on the box;
  §12 folds back counts/histograms only (D-056). No asset bytes were read here. The census corrects
  stored-direction counting; it does not verify every source-derived palette, frame-order or codec rule.
- All integers **little-endian**. Offsets below are **0-based within the decompressed `.art` stream**
  (the VFS/zlib layer of SA-01 has already produced the plain bytes).

## 1. File layout (overview)
```
[ ArtHeader : 132 ]
[ Palette[slot] : 1024 ]   × (number of non-zero PaletteId slots, slots 0..3 in order)
[ FrameHeader : 28 ]       × (storedBlobDirections × FrameCount)       ← all headers first
[ pixel data ]             × (storedBlobDirections × FrameCount)       ← then all pixel blobs, same order
```
The header reports `rotationCount = 8` and **8 populated per-direction `dataSize` totals** for the B-054
installed set, Static art included (§2.1–§2.4, §12). **Caution (B-067 re-run, §12.1):** the count of
*populated `dataSize` totals* (8) is **not** the same quantity as the count of frame-header+blob directions
actually stored on disk. B-076's byte-accounting-driven walk **measured** the stored count (§12.2): for Static
art it is overwhelmingly **1** (`k=1` closes 8888 of 9313 files, `k=3` closes 2), confirming H-ART-1; the
"8 stored blob directions" reading is withdrawn. A 13,993-file retail census verified that all 423
non-closing Static files open leniently at `k=1` and decode cleanly (`sum1==ds0==ds1==ds7` for 423/423,
`trail_max=14332`, `dec_fail=0`, `static_err=0`).
**Frame/rotation interleave — resolved for the engine (ARC-14, audit #11; `[!]` real-data residual):**
ArcNET's `ArtFormat` indexes `Frames[rotation][frame]` and walks **rotation-major, frame-minor**
(dir0 frame0, dir0 frame1, …, dir1 frame0, …), whereas `ArtConverter` names exported frames
`(frame/8)_(direction%8)`, i.e. **frame-major, direction-minor** (all 8 directions of frame 0, then frame 1, …).
The engine adopts **rotation-major** as binding: (a) D-117 already adopts ArcNET `ParseCore` as the only firm
reader source, so a frame-major engine mapping would contradict the reader's own direction walk; (b) the
byte-accounting censuses (§12.2/§12.3) cannot distinguish the two candidates — relabeling file-order slots
changes no byte count — and 867 of 6177 non-Static files (`frameCount=1`, §12.3 cross-tab) are
interleave-invariant, as is the whole D-117 lenient Static k=1 population (`rotations=1` collapses both
mappings); (c) all three engine call sites already drew rotation-major. The mapping is centralized in
`arc_art_frame_index()` (`src/fmt/art.{c,h}`): `index = stored_dir * frame_count + frame`, returning
`ARC_FMT_ERANGE` for out-of-range pairs (the caller decides whether to wrap, clamp, or fall back). Synthetic
8-dir×3-frame fixtures with per-slot distinct payloads pin the mapping in `tests/test_art_interleave.c` (the
frame-major candidate provably resolves to different slots there). `[!]` Residual: a visual render comparison
against the original engine (Proton) is owner-blocked (no real data on this host); if it ever contradicts
rotation-major, only `arc_art_frame_index` and this spec change — not the reader walks.

## 2. ArtHeader (132 bytes)

| Offset | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0x00 | 4 | u32 | `flags` | bitfield, §2.1 |
| 0x04 | 4 | u32 | `frameRate` | animation FPS (observed typ. 8 or 15; ArcNET) |
| 0x08 | 4 | u32 | `rotationCount` | B-054 histogram: 8:15502; informational; does not establish stored-blob direction count (§2.1–§2.4) |
| 0x0C | 16 | i32[4] | `paletteId[4]` | per-slot palette id; `0` = slot absent (no palette block written) |
| 0x1C | 4 | u32 | `actionFrame` | key frame (e.g. the hit/connect frame of an attack) |
| 0x20 | 4 | u32 | `frameCount` | frames **per direction** |
| 0x24 | 32 | u32[8] | `paletteData1` | 8 BGRA colour samples; semantics undocumented → **spike A4** |
| 0x44 | 32 | u32[8] | `dataSize[8]` | per-direction sum of that direction's frame-blob bytes; **not** a palette block (see note) |
| 0x64 | 32 | u32[8] | `paletteData2` | 8 BGRA colour samples; semantics undocumented → **spike A4** |

Total = 132 (`0x84`). **On-disk meanings are as tabled above.** The source-level names differ by reader:
the pinned ArcNET writer treats `0x44` as the eight little-endian per-direction `dataSize` totals and `0x64` as
`PaletteData2`, whereas `ArtConverter` names the `0x44` region `palette_data2[8]` and serializes each element
with `SaveCOLOR` — that source-level name does **not** make `0x44` a palette block on disk. `ArtConverter`'s
`palette_data1`/`palette_data3` are our `paletteData1` (`0x24`) / `paletteData2` (`0x64`). Preserve all three
32-byte regions verbatim for byte-exact round-trips even though the `paletteData*` meanings are unconfirmed
(spike A4). The ArcNET-vs-ArtConverter `0x44` naming split is still **to verify on user data (Mac)** (B-053).

### 2.1 `flags` bits (ArtFlags.cs)
| Bit | Value | Name | Effect |
|---|---|---|---|
| 0 | 0x1 | `Static` | runtime meaning and stored-blob direction count open (§12.1) |
| 1 | 0x2 | `Critter` | eight directions → 8 rotations |
| 2 | 0x4 | `Font` | glyphs packed into frames |

The source-derived `EffectiveRotationCount` rule (Static ⇒ 1) does not explain B-054 byte accounting:
all **9313 Static files** have **8 populated `dataSize` directions** (§12). These totals do not determine
the stored frame-header/blob count; that count remains UNVERIFIED (§12.1). The runtime
interpretation of Static and the relationship between its directions remain open; do not infer identical
direction data from populated totals. **B-076 (landed, §12.2) made the Static stored-blob direction count
byte-accounting-driven rather than a constant 8**, and the post-#45 Mac re-run measured it: Static art stores
overwhelmingly **1** blob direction (`k=1` for 8888 of 9313 files, `k=3` for 2; 423 close at no `k∈1..8`
but open leniently at `k=1` and decode cleanly in the retail census).
Eight populated `dataSize` totals do **not** validate eight stored-blob directions for Static — the earlier
D-057 hard-coded-8 walk reported truncation for exactly those 9313 files, which B-076 replaced.

### 2.2 `rotationCount`
The histogram is **8:15502**. This agrees with the old constant-field observation, but the instruction to
ignore it and collapse Static storage to one direction is withdrawn. Other header counts are untested.

### 2.3 Direction totals (`dataSize[8]`, 0x44)
Check 3 reports **(Static clear, 8 populated):6189** and **(Static set, 8 populated):9313**.
No file has only one populated direction. These counts do not prove the totals' relationship to decoded
frames or whether directions repeat the same headers/blobs/pixels; those are B-068 Mac probes.

### 2.4 Stored-direction byte accounting
The PR #29 one-direction Static assumption yielded **9326 byte-accounting mismatches** (**9313 Static +
13 non-static**). D-057 switched the walk to 8 directions for every file — but the **B-067 re-run (§12.1)
did not close check 1**: it now reports `parse_failures=9313` (error −2) **plus** `byte_accounting_mismatches=9326`.
The 9313 Static files that previously mismatched now report truncation instead (phase unverified). Neither
walk closed accounting. **B-076 (§12.2) derives the stored-blob direction count from byte-accounting instead
of a constant**, and the post-#45 re-run measured it: the eight populated `dataSize` totals (§2.3) **do**
differ from the stored frame-header+blob count (H-ART-1 confirmed) — Static stores overwhelmingly `k=1`
(8888 files), `k=3` (2), with 423 files closing at no `k∈1..8`. The retail census verified all 423
lenient Static files decode cleanly (`sum1==ds0==ds1==ds7` for 423/423, `trail_max=14332`,
`dec_fail=0`, `static_err=0`); all 12 non-static trailing files also decode cleanly (`trail_max=7`,
`dec_fail=0`, `nonstatic_err=0`). Large Static sprites can store uncompressed `width*height` in
`dataSize[0]` while an RLE/padding stream extends beyond that total.

## 3. Palette blocks
For each slot `s` in `0..3` **in order**, if `paletteId[s] != 0` a palette block of **256 entries × 4 bytes**
(1024 B) follows. Blocks appear back-to-back; absent slots consume no bytes.

| Offset in entry | Size | Field |
|---|---|---|
| 0 | 1 | Blue |
| 1 | 1 | Green |
| 2 | 1 | Red |
| 3 | 1 | Alpha (0xFF opaque in stored data) |

- Entry **index 0 is the transparency colour** (not drawn). On-disk entries are always 32-bit BGRA
  (`COLOR_4B`); the original converts to the active surface BPP at runtime (`tig_palette`, BPP-aware —
  exe `Unknown BPP in tig_palette_init()`). Our renderer composites 32-bit ARGB (D-032), so convert
  BGRA→ARGB once per palette.
- Number of palette blocks present = count of non-zero `paletteId[s]`. Typical art has slot 0 populated;
  multi-slot art is used for recolouring (see §6 `TAB_PALETTE_*`).
- **Explicit palette alpha rule (`UsesExplicitPaletteAlpha`, landed in PR #116 / D-138):**
  Per ArcNET `EditorArtPreviewBuilder.cs:204-213`, entry index 0 is always key transparency (`0x00000000`).
  For entries 1..255, if all non-key entries carry an alpha byte of 0, the engine defaults them to `0xFF`
  (fully opaque); if any non-key entry has a non-zero alpha, the explicit per-entry alpha is preserved,
  and the software compositor performs integer alpha blending (`blend_argb`) in `arc_surface_blit_argb`
  and `arc_surface_blit_argb_hflip`.

## 4. FrameHeader (28 bytes each)
There are `storedBlobDirections × frameCount` frame headers, **all before any pixel data**.
| Offset | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0x00 | 4 | u32 | `width` | pixels |
| 0x04 | 4 | u32 | `height` | pixels |
| 0x08 | 4 | u32 | `dataSize` | bytes of this frame's pixel blob in the file |
| 0x0C | 4 | i32 | `centerX` | hotspot X relative to top-left (signed) |
| 0x10 | 4 | i32 | `centerY` | hotspot Y |
| 0x14 | 4 | i32 | `deltaX` | per-frame movement offset (walk cycles); semantics partly **spike A2** |
| 0x18 | 4 | i32 | `deltaY` | per-frame movement offset |

## 5. Pixel data (per frame)
Each frame's blob is `dataSize` bytes, read in the same order as the headers (engine-side `(dir,frame)` mapping = rotation-major, §1/ARC-14).
- **Uncompressed:** if `dataSize == width × height`, the blob is raw 8-bit palette indices, one byte/pixel.
- **Current conservative decoder policy:** reject a frame if `dataSize > width × height`; do not
  silently accept unconsumed bytes. The former claim that RLE can only shrink data is not established.
  B-054 check 7 reports **2 oversized frames** under the current walk; whether they are valid codec
  cases, malformed data or a frame-location error is open (B-068). Re-check after B-067 fixes the walk
  before changing the codec rule. `artconverter.cpp` selects RLE only for a smaller blob.
- **RLE:** otherwise (i.e. `dataSize < width × height`) decode the `dataSize`-byte blob with **checked reads**,
  producing exactly `width × height` indices:
  1. read control byte `c`; `count = c & 0x7F`.
  2. if `c & 0x80 == 0` → **run**: reject if `count` exceeds the remaining output capacity or the `fill` byte
     is unavailable; otherwise read one `fill` byte and emit `count` copies of it.
  3. if `c & 0x80 != 0` → **literal**: reject if `count` exceeds the remaining output capacity or the
     remaining blob bytes; otherwise copy the next `count` bytes verbatim.
  4. Reject the frame if any read would exceed `dataSize`, or if the blob ends before exactly
     `width × height` indices are produced; accept it only once exactly `width × height` indices are emitted.
- Pixels are stored **bottom-to-top**: output row 0 is the **bottom** row of the sprite (ArcNET /
  `artconverter.cpp`). Flip vertically when blitting into a top-down ARGB surface.
- Index 0 pixels are transparent (skip in the composite).

**Edge cases**
- `count == 0` consumes the control byte and emits no output; it cannot cause an unbounded loop because every
  iteration consumes at least one blob byte. Bound the loop by the remaining output capacity and by the
  remaining blob bytes (`dataSize`), as ArcNET does, and reject the frame if the blob ends before the required
  output is produced.
- Static art: all eight `dataSize` directions are populated in B-054 (§2.1–§2.4). Do not treat eight
  populated totals as proof of stored headers/blobs; determine the stored count via §12.1. Direction identity and runtime use remain open (B-068).
- `badart.art` / `blank.art` are the engine's fallback art ids (exe strings) — an unresolved art request
  loads them rather than failing hard; the decoder itself should surface a clean error and let the caller
  substitute the fallback id.

## 6. Art ids (AID) — how art is addressed (ArtId.cs)
Art is requested at runtime by a 32-bit **AID**, not by filename; the loader maps the AID's type + number
to the `art\...` path templates (exe strings, e.g. `art\tile\%s%s%c%c.art`,
`art\critter\%s%c\%s%c%s%c%c%c.art`, `art\Facade\%s.art`). The decoder in B-009 does not need to build AIDs,
but the impl's art manager does. Layout (ArcNET, matching `tig_art_id_*`):
- **Type** = bits 28..31: 0 Tile/None, 1 Wall, 2 Critter, 3 Portal, 4 Scenery, 5 Interface, 6 Item,
  7 Container, 8 Misc, 9 Light, 10 Roof, 11 Facade, 12 Monster, 13 UniqueNpc, 14 EyeCandy.
- **Frame / palette / number** sub-fields are **type-specific** (e.g. generic frame = bits 14..18 mask 0x1F;
  Interface/Misc frame = bits 8..15; palette = bits 4..5 for most types; Roof carries fade/fill/mirror bits).
  Use ArcNET `ArtId` as the reference implementation; do not hand-roll the per-type masks. Full per-type
  mask table = ArcNET `ArtId.cs`; treated here as a pointer, not duplicated.
- `TAB_PALETTE_MASK / _ORIGINAL / _OVERRIDE` (exe) are the runtime palette-swap tables used with the AID
  palette slot for critter tinting/recolour; exact mapping of an override slot → file palette block is
  **spike A1**.

### 6.1 Tile ArtID and Canonical Tile Art Naming (B-097 / D-109)
**Real-install status (D-110, `fmt-mob-sec.md` §15.5):** layout confirmed for type-0 words; 93.8% of tiles resolve to an existing tile `.art`, all resolved arts parse. Sub-fields below marked [UNVERIFIED] are confirmed in range on real data; their rendering meaning is confirmed once a real map renders (B-098).
The Tile ArtID (type = 0) layout extracted from ArcNET (MIT) `ArtId.cs` and `WorkspaceTileArtCatalogBuilder.cs`
is implemented in `src/art/tileaid.{c,h}`:
- **Type**: bits 28..31 == 0 (`ARC_TILE_AID_TYPE_TILE`)
- **Primary tile name index `num1`**: bits 22..27 (0..63) [UNVERIFIED]
- **Secondary tile name index `num2`**: bits 16..21 (0..63) [UNVERIFIED]
- **Edge / transition index `raw_edge`**: bits 12..15 (0..15) [UNVERIFIED]
- **Frame / variant index `raw_frame`**: bits 9..11 (0..7) [UNVERIFIED]
- **Tile type flag `tile_type`**: bit 8 (0 = indoor, 1 = outdoor) [UNVERIFIED]
- **Primary flippable flag `flippable1`**: bit 7 (0 or 1) [UNVERIFIED]
- **Secondary flippable flag `flippable2`**: bit 6 (0 or 1) [UNVERIFIED]
- **Reserved**: bits 1..5 (0 on all 8301814 real type-0 tiles, D-110)
- **Mirrored flag `mirrored`**: bit 0 (0 or 1) [UNVERIFIED]

**Tile name table (`tilename.mes`):**
Resolved via VFS from `art/tile/tilename.mes`. Message indices map to four-character base names in four 100-entry banks:
- `0..99`: outdoor flippable (`tile_type=1, flippable=1`)
- `100..199`: outdoor non-flippable (`tile_type=1, flippable=0`)
- `200..299`: indoor flippable (`tile_type=0, flippable=1`)
- `300..399`: indoor non-flippable (`tile_type=0, flippable=0`)

**Canonical key construction (`art\tile\%s%s%c%c.art`):**
- When `mirrored == 1`, edge is transformed through table `{0, 1, 2, 9, 4, 5, 12, 13, 2, 9, 10, 11, 12, 13, 14, 15}`.
- 16 edge codes: `'0', '6', 'b', '4', '8', '9', '2', '3', '7', 'e', 'a', '5', 'd', 'c', '1', '0'`.
- Frame code: `'a' + (frame & 7)`.
- If `edge == 15` or `name1 == name2`: solid base `art\tile\%sbse%c%c.art` with `(name1, edgeCode, frameCode)`.
- If `edge == 0`: solid base `art\tile\%sbse0%c.art` with `(name2, frameCode)`.
- Indoor tiles (order == -1): single base `art\tile\%sbse%c%c.art`.
- Outdoor transitions: if `order1 < order2`, transition `%s%s%c%c.art` with `(name1, name2, edgeCode, frameCode)`;
  otherwise inverse transition `%s%s%c%c.art` with `(name2, name1, edgeCode[15 - edge], frameCode)`.

**Alternate edge mapping and fallback sequence (B-098 / D-111):** On the real install (D-112, `fmt-mob-sec.md` §15.6) the primary rule resolves all but 474 distinct words, which are all mirrored transitions, and step 1 resolves all 474; steps 2–4 are never needed. Every tile art has exactly 1 frame.
ArcNET `WorkspaceTileArtCatalogBuilder.cs` documents an alternate edge mapping table `s_tile_edge_alternate_clear`:
`{0, 1, 8, 3, 4, 5, 6, 7, 8, 3, 10, 11, 6, 7, 14, 15}` [UNVERIFIED].
When transition art is absent from the install, an explicit 4-step fallback sequence is evaluated (`arc_tile_aid_build_fallback_key`):
1. `ARC_TILE_FALLBACK_ALTERNATE_EDGE` (mode 1): Alternate edge table mapping [UNVERIFIED].
2. `ARC_TILE_FALLBACK_INVERSE_PAIR` (mode 2): Inverted transition pair `(name2, name1, edge 15 - edge)` [UNVERIFIED].
3. `ARC_TILE_FALLBACK_BASE_NAME1` (mode 3): Primary solid base `art\tile\%sbse%c%c.art` [UNVERIFIED].
4. `ARC_TILE_FALLBACK_BASE_NAME2` (mode 4): Secondary solid base `art\tile\%sbse0%c.art` [UNVERIFIED].

### 6.2 Facade ArtID and Canonical Facade Art Naming (B-098 / D-111)
**Real-install status (D-112, `fmt-mob-sec.md` §15.6):** facade tile words (type nibble 11, 3.3% of tiles) all resolve: 320 distinct facade numbers up to 372, all keys exist and parse; frame index stays below the art's frame count for every word (frame counts 1..639). The number, frame and tile-type fields are confirmed in range; tag, bit 26 and walkable stay [UNVERIFIED] until the renderer uses them.
Extracted from ArcNET (MIT) `ArtId.cs`, `EditorMapFacadePaintableSceneBuilder.cs`, and `FacWalkFormat.cs` and implemented in libc-only pure `src/art/tileaid.{c,h}`:
- **Type**: bits 28..31 == 11 (`0xBu`, `ARC_AID_TYPE_FACADE`)
- **Facade number bit 8**: bit 27 (`facade_number` bit 8) [UNVERIFIED]
- **Bit 26 flag**: bit 26 (`bit26`, 0 or 1) [UNVERIFIED]
- **Tile type**: bit 25 (`tile_type`: 0 = indoor, 1 = outdoor) [UNVERIFIED]
- **Facade number bits 0..7**: bits 17..24 (combined with bit 27 to form 9-bit `facade_number` 0..511) [UNVERIFIED]
- **Tag**: bits 11..16 (6-bit tag, 0..63) [UNVERIFIED]
- **Frame index**: bits 1..10 (10-bit frame index, 0..1023) [UNVERIFIED]
- **Walkable flag**: bit 0 (`walkable`, 0 or 1) [UNVERIFIED]

**Facade name table (`facadename.mes`):**
Resolved via VFS from `art/facade/facadename.mes`. Message keys map directly to facade base names (e.g. `{100}{fac01}`) with max base name length 15 characters (plus NUL).

**Canonical facade art key construction (`art\facade\%s.art`):**
- Name looked up from `facadename.mes` using `facade_number`.
- Art key: `art\facade\%s.art` [UNVERIFIED].
- Frame index inside the art file corresponds to `frame` (bits 1..10).

**FacWalk key construction (`art\facade\facwalk.%02X`):**
- Walkability mask / metadata key: `art\facade\facwalk.%02X` where `%02X` formats the full 9-bit `facade_number` without masking to 8 bits, following ArcNET (`EditorMapFacadePaintableSceneBuilder.GetFacadeWalkAssetPath`: `$"art/facade/facwalk.{artId.FacadeNumber:X2}"`), so numbers >= 256 produce 3 hex digits [UNVERIFIED].

**Unified SEC Tile Word Dispatch (`arc_tile_resolve_key`):**
- Type 0 (`ARC_AID_TYPE_TILE`): Dispatches to canonical tile key builder `arc_tile_aid_build_key` (frame index 0).
- Type 11 (`ARC_AID_TYPE_FACADE`): Dispatches to canonical facade key builder `arc_facade_aid_build_key` and outputs `frame` index.
- Any other art type nibble: returns `ARC_FMT_EINVAL`.

> **TODO (renderer / scene):** In `src/scene/scene.c`, `arc_scene_default_resolve_art` currently resolves art via demo fallback;
> wiring it to `arc_tile_aid_build_key` / `arc_tile_build_key_from_raw` is left for future scene/renderer tasks
> once real-install census confirmation of D-109 is complete.

### 6.3 Real Ground Tile and Facade Rendering (B-099 / D-113)
Ground tile rendering uses real art resolution implemented in `src/art/tileres.{c,h}` (`arc_tileres`), projecting tiles and facades to the screen via `arc_real_map_scene` (`src/map/mapscene.{c,h}`).
- **Tile Dimensions**: 80×40 pixels [UNVERIFIED] (`CeTerrainTileWidth = 80`, `CeTerrainTileHeight = 40` from ArcNET `EditorMapFloorRenderRequest.cs`).
- **Projection**: Screen coordinates `sx = ox + (ry - rx) * 40`, `sy = oy + (rx + ry) * 20` [UNVERIFIED] from ArcNET (`EditorMapFloorRenderBuilder.cs`, `EditorMapSceneRenderSpaceMath.cs`).
- **Anchor**: Ground tile screen blit anchor `dx = sx - 39`, `dy = sy` [UNVERIFIED] from ArcNET (`EditorMapPaintableScene.cs:1315-1316, 2123-2124`). Facade frames are queued as `FloorTile` items (`EditorMapFacadePaintableSceneBuilder.cs:40-47`) and use the identical screen blit anchor `dx = sx - 39`, `dy = sy` without hotspot offsets (`EditorMapRenderSprite.cs:734-744`).
- **Draw Order**: Diagonal tile draw order sorting key `sortKey = (tx + ty) * 10_000_000 + ty` [UNVERIFIED] from ArcNET (`EditorMapFloorRenderBuilder.cs`).
- **Mirrored Tiles**: Ground tiles (ArtID type 0) honor bit 0 (`mirrored`) by horizontal flip via `arc_surface_blit_argb_hflip` [UNVERIFIED] from ArcNET (`EditorMapRenderSprite.cs`). Facades (type 11) never flip.
- **Ground-Only Scene**: `arc_real_map_scene` sets adapter `ground_only = 1` and suppresses sector lights and objects, ensuring real ground rendering emits no unmapped light objects and produces zero fallback draws.
- **Iso Screen-Bounds Culling**: Destination bounding boxes (80×40 for ground tiles; real frame dimensions via `arc_artres_frame_dims` for facades) are tested against screen bounds before calling `arc_artres_use`, preventing pin table exhaustion (`ARC_ARTRES_MAX_VISIBLE = 512`) from off-screen facade frames. Culled tiles increment `tiles_culled`; on-screen draws increment `tile_sprites_drawn` and `distinct_arts`; pin table rejections increment `pin_overflow`.

### 6.4 Real-install render census (B-099, `census render`, D-114)
Evidence: Mac run of merged PR #92 (head 82f3e5a, merge 0d8dbc8; identical tree) of `arcport-fmt census render`, one 960×600 frame per map at its center. Aggregates kept outside git (box `/workspace/arcanum-spike/b099/`; 2.1 s, 43 MB max RSS, 0 path hits).

| Aspect | Observation |
|---|---|
| maps | 81 rendered, 0 errors |
| tiles | 3844 queried per frame; 278782 culled in total; 32582 drawn in total (403 per full frame) |
| fallbacks | `sum_fallback_draws=0`, `maps_with_fallbacks=0`, `sum_distinct_overflow=0` |
| distinct arts | max 77 per frame (cap 512) |
| coverage | `maps_blank=10` (nonblack < 0.01; likely the map center lies outside populated sectors, not yet verified), nonblack min 0.0, max 1.0 |

The pre-fix run (before fix1) had 4999 fallback draws over 54 maps. All of them came from sector lights drawn as object fallbacks; the ground-only scene removes them. **Consequence:** the ground layer (tiles + facades) renders fully from real art with the §6.3 projection. Visual check of one frame: seamless terrain, no swatches. The projection constants in §6.3 stay [UNVERIFIED] against the original renderer, but they are consistent on real data. Next: the object/sprite layer (B-100).

### 6.5 Object ArtID, Resolution Rules, and Sprite Pass (B-100 / D-115)

Sources of truth: ArcNET (MIT, `/tmp/arcnet` outside git):
- `src/Core/ArcNET.Core/Primitives/ArtId.cs` (ArtID bitfields and type dispatch)
- `src/GameObjects/ArcNET.GameObjects/ObjectField.cs` and `Types/ObjectCommonFieldsCodec.cs` (common field bits: CurrentAid 0, Location 1, OffsetX 2, OffsetY 3, BlitFlags 8, ObjectFlags 18, Aid 23, SceneryFlags 64)
- `src/GameObjects/ArcNET.GameObjects/Flags/ObjectFlags.cs` (Destroyed 0x1, Off 0x2, Flat 0x4, DontDraw 0x100, Invisible 0x200, Inventory 0x1000)
- `src/GameObjects/ArcNET.GameObjects/Flags/SceneryFlags.cs` (UnderAllScenery 0x200)
- `src/Editor/ArcNET.Editor/EditorWorkspace.cs` (message table loading, `TryResolve*ArtAssetPath`, candidate and fallback chains, `NormalizeWallDamageAndPiece`, `NormalizeCritterArtParts`, `NormalizeUniqueNpcArtParts`)
- `src/Editor/ArcNET.Editor/EditorMapRenderSprite.cs` (lines 725-760, 835-855: hotspot anchoring, wall/portal rotation offsets, horizontal coordinate mirroring)
- `src/Editor/ArcNET.Editor/EditorMapFloorRenderBuilder.cs` (lines 2565-2610, 3862-3980: object 3-band sorting and same-tile draw order)
- `src/Editor/ArcNET.Editor/EditorMapPaintableScene.cs` and `EditorMapObjectRenderItem.cs` (isometric tile anchoring: anchorX = sx, anchorY = sy + 20)

#### 6.5.1 Common Object Fields and Not-Drawn Flags
Game objects in SEC sectors and `.mob` files resolve their visual properties through prototype inheritance (`arc_map_resolve_obj_fields` in `src/map/objfield.{c,h}`):
- **CurrentAid** (`ARC_OBJ_FIELD_CURRENT_AID`, bit 0, `ARC_PRO_WT_INT32`): Primary ArtID. If absent or 0, falls back to **Aid** (`ARC_OBJ_FIELD_AID`, bit 23) [UNVERIFIED].
- **Location** (`ARC_OBJ_FIELD_LOCATION`, bit 1, presence-prefixed `ARC_PRO_WT_INT64`): Upper 32 bits = tile Y, lower 32 bits = tile X [UNVERIFIED].
- **OffsetX / OffsetY** (`ARC_OBJ_FIELD_OFFSET_X`/`_Y`, bits 2 and 3, `ARC_PRO_WT_INT32`): Pixel sub-tile blit offset [UNVERIFIED].
- **BlitFlags** (`ARC_OBJ_FIELD_BLIT_FLAGS`, bit 8, `ARC_PRO_WT_INT32`) [UNVERIFIED].
- **ObjectFlags** (`ARC_OBJ_FIELD_OBJECT_FLAGS`, bit 18, `ARC_PRO_WT_INT32`) [UNVERIFIED]:
  - `ARC_OBJ_FLAG_DESTROYED` (`0x0001`): Object is destroyed -> skipped from drawing.
  - `ARC_OBJ_FLAG_OFF` (`0x0002`): Object is turned off -> skipped from drawing.
  - `ARC_OBJ_FLAG_FLAT` (`0x0004`): Flat object -> sorted into Band 1 (drawn below non-flat objects).
  - `ARC_OBJ_FLAG_DONT_DRAW` (`0x0100`): Drawing disabled -> skipped from drawing.
  - `ARC_OBJ_FLAG_INVISIBLE` (`0x0200`): Object invisible -> skipped from drawing.
  - `ARC_OBJ_FLAG_INVENTORY` (`0x1000`): Inside container/critter inventory -> skipped from drawing.
  - `is_not_drawn`: Bitmask `0x1303` (`DESTROYED | OFF | DONT_DRAW | INVISIBLE | INVENTORY`). Any set bit skips drawing.
- **SceneryFlags** (`ARC_OBJ_FIELD_SCENERY_FLAGS`, bit 64, valid for `object_type == ARC_OBJ_TYPE_SCENERY`) [UNVERIFIED]:
  - `ARC_SCENERY_FLAG_UNDER_ALL` (`0x0200`): Sorted into Band 0 (drawn before all other scenery and flat objects).
- **Error Propagation**: `arc_map_resolve_obj_fields` returns 0 for present fields or defined absences (`ARC_FIELD_ABSENT`, `ARC_FIELD_PROTO_MISSING`), but propagates all non-OK errors (I/O, allocation, or data corruption from `arc_proto_resolve_field`) upward as its return code. Callers skip the object and increment `objects_field_error` (or `field_errors` in `census objart`), preventing corrupt objects from drawing as absent-field fallbacks.

#### 6.5.2 Object ArtID Bitfields per Type Nibble
The high 4 bits (bits 28..31) determine the object art type (`arc_objaid_decode` in `src/art/objaid.{c,h}`):
- **Wall (1, `0x1`)**: bits 20..27 `wall_structure_index` (0..255); bits 14..19 `wall_piece` (0..63); bits 11..13 `wall_rotation` (0..7); bits 8..9 `wall_variation` (0..3); bits 7, 10 `wall_damage` (`raw & 0x480u`); bits 4..5 `palette_index` (0..3) [UNVERIFIED].
- **Critter (2, `0x2`)**: bit 27 `critter_gender` (0=F, 1=M); bits 24..26 `critter_body_type` (0..4); bits 20..23 `critter_armor_type` (0..8); bit 19 `critter_shield` (0 or 1); bits 14..18 `frame_index` (0..31); bits 11..13 `wall_rotation` (0..7); bits 6..10 `critter_animation` (0..31); bits 4..5 `palette_index` (0..3); bits 0..3 `critter_weapon` (0..14) [UNVERIFIED].
- **Portal (3, `0x3`)**: bits 19..27 `portal_num` (0..511); bits 14..18 `frame_index` (0..31); bits 11..13 `wall_rotation` (0..7); bit 10 `portal_type` (0 or 1); bit 9 `portal_damaged` (`raw & 0x200u`); bits 4..5 `palette_index` (0..3) [UNVERIFIED].
- **Scenery (4, `0x4`) & Container (7, `0x7`)**: bits 19..27 `scenery_num` (0..511); bits 14..18 `frame_index` (0..31); bits 11..13 `wall_rotation` (0..7); bits 6..10 `scenery_type` (0..31); bits 4..5 `palette_index` (0..3) [UNVERIFIED].
- **Interface (5, `0x5`)**: bits 16..27 `art_num` (12-bit message index, 0..4095 per ArcNET `ArtId.cs`); bits 8..15 `frame_index` (0..255); bits 4..5 `palette_index` (0..3) [UNVERIFIED].
- **Item (6, `0x6`)**: bits 17..27 `item_num` (0..2047); bits 14..16 `item_armor_coverage` (0..7); bits 12..13 `item_disposition` (0..3); bits 6..9 `item_subtype` (0..15); bits 4..5 `palette_index` (0..3); bits 0..3 `item_type` (0..15) [UNVERIFIED].
- **Misc (8, `0x8`)**: bits 19..27 `art_num` (0..511); bits 8..15 `frame_index` (0..255); bits 4..5 `palette_index` (0..3) [UNVERIFIED].
- **Light (9, `0x9`)**: bits 19..27 `art_num` (0..511); bits 12..18 `frame_index` (0..127); `palette_index = 0` [UNVERIFIED].
- **Roof (10, `0xA`)**: bits 19..27 `roof_num` (0..511); bits 14..18 `frame_index` (0..31); bit 13 `roof_fill` (0 or 1); bit 12 `roof_fade` (0 or 1); bits 4..5 `palette_index` (0..3); bit 0 `roof_mirrored` (0 or 1) [UNVERIFIED].
- **Facade (11, `0xB`)**: See §6.2.
- **Monster (12, `0xC`)**: bits 23..27 `monster_species` (0..31); bits 20..22 `critter_armor_type` (0..7); bit 19 `critter_shield` (0 or 1); bits 14..18 `frame_index` (0..31); bits 11..13 `wall_rotation` (0..7); bits 6..10 `critter_animation` (0..31); bits 4..5 `palette_index` (0..3); bits 0..3 `critter_weapon` (0..14) [UNVERIFIED].
- **UniqueNpc (13, `0xD`)**: bits 20..27 `unique_npc_number` (0..255); bit 19 `critter_shield` (0 or 1); bits 14..18 `frame_index` (0..31); bits 11..13 `wall_rotation` (0..7); bits 6..10 `critter_animation` (0..31); bits 4..5 `palette_index` (0..3); bits 0..3 `critter_weapon` (0..14) [UNVERIFIED].
- **EyeCandy (14, `0xE`)**: bits 19..27 `eye_candy_msg_idx` (0..511); bits 12..18 `frame_index` (0..127); bit 8 `eye_candy_translucent` (0 or 1); bits 6..7 `eye_candy_type` (0..2); bits 4..5 `palette_index` (0..3) [UNVERIFIED].

#### 6.5.3 Resolution Rules, Message Tables, and Fallback Chains
- **Null Aid (`aid == 0`) Sentinel**: In ArcNET (`EditorWorkspace.cs:2913-2917, 4454-4475`, `EditorMapRenderSprite.cs:286, 345, 383`), `aid == 0` is the null sentinel. `arc_objaid_resolve` rejects `aid == 0` immediately with `ARC_OBJAID_ENULL` (-12). Both `collect_sector_sprites` and `census objart` skip objects with `aid == 0` / unresolved aid or without Location (`skipped_null_aid`, `skipped_no_location`), and never count them as nibble 0 `key_ok`.
- **Message Token Rule**: Per ArcNET `TryGetFirstMessageToken` (`EditorWorkspace.cs:2704, 3727-3755, 3757-3765`), message entries are parsed with a shared helper skipping leading whitespace before extracting the first whitespace-delimited token for `resolve_monster`, `resolve_unique_npc`, `resolve_eye_candy`, and `resolve_message_entry_path`. In `resolve_eye_candy`, tokens containing '/', '\\', or '.' are rejected and the scan continues to the next index (never truncated, `TryNormalizeTileFamilyToken`, `EditorWorkspace.cs:3822`). Resolved art paths never contain whitespace.
- **Exists Probe & Fallback Step Preservation**: `real_map_resolve_art` passes an exists callback backed by `arc_map_source`. Chained resolvers (Tile, Roof, Wall, Critter, Monster, UniqueNpc, Scenery, Container, Item, Light, EyeCandy) maintain temporary result structures per step and only copy to output if that step's file exists; if nothing exists, the primary candidate and branch are preserved, and a missing optional table does not set `table_missing` if an earlier step found a key.
- **Scenery (`art/scenery/scenery.mes`) & Container (`art/container/container.mes`)**: Primary index `1000 * scenery_type + scenery_num`. If candidate file is missing, fallback to big-endian index `(aid & 0x00FFFF00u) >> 8` [UNVERIFIED]. On retail Arcanum game data, census objart nibble 7 reports `key_ok=610` but `file_exists=608` with `missing=1` distinct key; investigation confirmed that ArcNET implements only the primary index and big-endian index fallbacks, and the referenced art file for those 2 container objects is genuinely absent on disk in vanilla/UAP assets (correct behavior, not a code regression).
- **Wall (`art/wall/structure.mes` & `art/wall/wallname.mes`)**: Look up `wall_structure_index` in `structure.mes` to get interior/exterior 3-character prefixes. Piece suffix chosen from 46 piece codes (`s_wallPieceSuffixes` in `objaid.c:12-23`). Damage normalized per `NormalizeWallDamageAndPiece` (damage swap on rotations 2, 3, 6, 7; pieces 7 and 8 normalized to 0). Candidate template: `art\wall\%s%s%c%d.art` (damage char 'U' undamaged, 'L' left, 'R' right). If damaged variant is missing, falls back to opposite side ('R' vs 'L') and then undamaged ('U') [UNVERIFIED].
- **Critter, Monster, UniqueNpc**: Equipment normalized per animation: explode (24) clears armor/shield/weapon/gender; walk (1) clears shield; run/death (6..19) clears weapon and shield; stunned (23) forces unarmed ('A'). For Critters, plate armor (4 or 6) forces male code 'X'. Monster species looked up in `art/monster/monster.mes`. Unique NPC number looked up in `art/unique_npc/unique_npc.mes`. If animation 0 and weapon 0 are missing, falls back to unarmed weapon code 'B' [UNVERIFIED].
- **Portal (`art/portal/portal.mes`)**: Primary index `(portal_type == 0) ? (portal_num + 1001) : portal_num`. If damaged flag (bit 9, `0x200u`) is set, tries damaged variant by replacing character at `Length - 6` with `'D'` (e.g. `dor_0100.art` -> `dor_01D0.art`) [UNVERIFIED].
- **Item (`art/item/item_ground.mes`, `item_inven.mes`, `item_paper.mes`, `item_schematic.mes`)**: Table selected by disposition (0 ground, 2 paper, 3 schematic, other inventory). Primary index `num + 20 * (subtype + 50 * type)` + armor coverage offset. Fallback: big-endian index in `item_ground.mes` [UNVERIFIED].
- **Roof (`art/roof/roofname.mes`)**: Roofs are a separate layer (`EditorMapRenderQueueItemKind.Roof`, sort key 800M) and are out of scope for B-100 sprite pass. Resolution maps to `roofname.mes` with fallback to EyeCandy [UNVERIFIED].
- **EyeCandy (`art/eye_candy/eye_candy.mes`)**: Scan candidate loop from `msg_idx` up to 512, trying type codes 'F', 'B', 'U' (`art\eye_candy\%s_%c.art`) [UNVERIFIED].
- **Zero-Prefix Fallback Chain**: For ArtIDs with nibble 0 (type 0): Tile table lookup -> Alternate Edge probe (`arc_tile_aid_build_fallback_key` with `ARC_TILE_FALLBACK_ALTERNATE_EDGE`, skipped if alternate path equals primary path per `EditorWorkspace.cs:3360-3376`) -> UniqueNpc (`0xD0000000 | aid`) -> Critter (`0x20000000 | aid`) -> Monster (`0xC0000000 | aid`) [UNVERIFIED]. On fallthrough to UniqueNpc/Critter/Monster, `frame_index` `((aid >> 14) & 0x1F)` and `rotation` `((aid >> 11) & 0x7)` are decoded from the rewritten aid into per-step temps.

#### 6.5.4 Sprite Pass: Hotspot Anchoring and Draw Order
When `--objects` is specified in `arcport-fmt render` or `census render`:
- **Screen Position Anchor**: In isometric projection (`iso_mode == 1`), `anchorX = sx`, `anchorY = sy + 20` (where `sx = (ty - tx) * 40`, `sy = (tx + ty) * 20`).
  Effective position: `posX = anchorX + offset_x`, `posY = anchorY + offset_y` [UNVERIFIED].
- **Rotation Rule (ArcNET Static vs non-Static)**: Per ArcNET `GetEmbeddedCritterRotationIndex` (`EditorMapScenePreviewBuilder.cs:792`) and `EditorMapRenderSprite.cs:597-600, 705-708; ArtFormat.cs:111`, `UsesArtIdRotation` applies to Wall (1), Critter (2), Portal (3), Scenery (4), Monster (12), and UniqueNpc (13). Embedded rotation is returned via `rotation_out` by the resolver callback (`arc_scene_art_resolver`, filled from `res.rotation`), serving as the single source of embedded rotation so that rewritten fallbacks (such as nibble-0 AIDs falling through to Critter/Monster/UniqueNpc) preserve their decoded rotation into rendering. The scene drops the type-nibble switch and uses `raw_rot = rot` directly. For Static art (`flags & ARC_ART_FLAG_STATIC`), `EffectiveRotationCount = 1`, collapsing ArtID rotation to stored direction `rot % 1 = 0`. Non-Static art has `EffectiveRotationCount = 8`. In both the renderer and `census objart`, collapsed rotations are counted separately as `static_rotation_collapsed`, and `rotation_oob` is evaluated only against the effective stored direction count across all rotation-capable types.
- **Hotspot Adjustment**: Hotspots (`cx, cy`) from ART frame header are adjusted:
  - For Wall (1) and Portal (3): if `rotation < 2 || rotation > 5`, `cx -= 40`, `cy += 20` [UNVERIFIED].
  - If `(aid & 1) != 0` (mirrored): `cx = width - cx - 2` [UNVERIFIED].
  - Object sprites do **not** flip pixels horizontally (only floor tiles flip pixels).
  - Final top-left destination: `dx = posX - adjusted_cx`, `dy = posY - adjusted_cy` [UNVERIFIED].
- **Draw Order Sorting**: Matches ArcNET `EditorMapFloorRenderBuilder.cs` (`InsertCeSameTileObject`/`BuildCeSameTileOrders` lines 2532–2610, `SortRawItems` line 2750, `BuildRenderQueue` lines 3873–3975):
  - **Same Tile Order**: each tile's objects are assigned `same_tile_order` by insertion in sector object arrival order:
    1. Flat objects go before the first non-flat (or at the front if UnderAllScenery).
    2. Wall (0) goes before an existing Portal (1).
    3. Portal (1) goes after an existing Wall (0).
    4. Otherwise insert before first non-flat existing object with smaller `(primary, secondary)` offset components.
    5. Else append.
  - **Total Order Comparator**: objects are sorted by `(band, base_draw_order, same_tile_order, tx, ty, arrival_order)` with no type comparisons in the comparator, forming a strict total ordering:
    - **Band 0 (UnderAllScenery, sort key 100M)**: Scenery objects with `ARC_SCENERY_FLAG_UNDER_ALL` (0x200).
    - **Band 1 (Flat, sort key 200M)**: Non-UnderAll objects with `ARC_OBJ_FLAG_FLAT` (0x0004).
    - **Band 2 (NonFlat, sort key 600M)**: All other objects.
    - Bands 0 and 1 compare `base_draw_order` before `same_tile_order` and `arrival_order` [UNVERIFIED].
- **Viewport Collection and Culling**:
  - Objects and sector lights are filtered to the adapter view tile window `[view_tx - MARGIN, view_tx + view_tw + MARGIN) x [view_ty - MARGIN, view_ty + view_th + MARGIN)` before appending to `ad->objs` (`MARGIN = ARC_SCENE_OBJECT_CULL_MARGIN_TILES = 16`). Off-camera objects never consume slots in `ARC_MAP_SCENE_MAX_OBJS (4096)`.
  - `objects_skipped` (and `skipped_null_aid`) are counted only for objects strictly inside the camera window `[view_tx, view_tx + view_tw) x [view_ty, view_ty + view_th)`. Tall/wide objects in the margin are collected for drawing without inflating `objects_skipped`.
  - Field resolution errors from corrupted prototypes increment `objects_field_error` and skip the object; errors are reported in `render` and `census render` (per map and totals `sum_objects_field_error`).
  - Adapter stats (`objects_skipped`, `objects_overflow`, `objects_field_error`, `total_objs_seen`) accumulate across frames, resetting after `arc_scene_init` so stats reflect rendered frames.
  - If `ad->objs` overflows, `objects_overflow` is incremented and reported in `render` and `census render` (per map and totals `sum_objects_overflow`).
- **Lights**: Excluded from object sprite pass per ArcNET (`EditorMapRenderQueueItemKind.Light` is a lighting mask, not an object sprite).
- **Screen-Bounds Culling & Fallback Tracking**: Screen-bounds rectangle test performed with 64-bit integer math before `arc_artres_use`, preventing cache pollution and pin table exhaustion. Culled objects increment `objects_culled`; drawn objects increment `objects_drawn`; fallbacks increment `object_fallbacks`. When an existing file fails header parsing, `object_fallbacks_parse` is incremented. When `arc_artres_use` returns NULL due to pin-table exhaustion, `pin_overflow` is incremented rather than `object_fallbacks_parse`, maintaining the invariant `object_fallbacks >= object_fallbacks_parse`. Both `fallback_draws` and `sum_fallback_draws` in `census render` include object fallbacks in addition to ground tile fallbacks. In `census objart`, parse failures are split by error code and `distinct_parse_fail_files` is tracked. Unknown/invalid art types (nibble 15) are counted as `invalid_art_type`.


### 6.6 Real-install object census (B-100, `census objart` and `census render --objects`, D-116)

Evidence: Mac real install. `arcport-fmt census objart` and `census render --objects` were run on 2026-11-01 at the merged B-100 head `fd48d28` (PR #94, merge `1549a5f`). Only aggregate output is kept, outside git in the box's `/workspace/arcanum-spike/b100/` (counts only, no file names). `census objart` took 1.1 s with 38 MB max RSS; `census render --objects` took 8.4 s with 50 MB.

| Check | Aggregate observation | Consequence |
|---|---|---|
| Objects | `total_objects=277258`; `drawn_objects=266838`; skipped 10420 (`inventory=7630, dont_draw=2063, off=746, invisible=6, destroyed=0`) | Same object total as `fmt-mob-sec.md` §15 (277258); the not-drawn mask `0x1303` holds. |
| Null aid / location / field errors | `skipped_null_aid=0, skipped_no_location=0, field_errors=0` | Every object carries an aid and a location; prototype field resolution never fails. |
| Key resolution | every nibble `key_missing=0, table_missing=0`; `distinct_keys total=3526 missing=1` | Every candidate/fallback chain finds a key. 1 distinct key (2 container objects, nibble 7) names a file absent from the install: `file_exists=608/610`. |
| Invalid art type | `invalid_art_type=1` (1 object, nibble 15) | Reported, never drawn. |
| ART parse | all parse failures are `-9` (`ARC_FMT_EDIRS`): 2669 objects over `distinct_parse_fail_files=51`. Per nibble: walls 606/89381, portals 38/2107, scenery 142/171364, items 400/8025, eye candy 1483/1998 | These are the §12.2 no-closing-`k` Static files. That reader rule is the only open blocker for object art (B-101, D-117). |
| Rotation | `rotation_oob=0` for every nibble; `static_rotation_collapsed`: walls 88775, portals 2069, scenery 170, unique NPC 2 | The ArcNET Static rule (1 effective direction) explains every former wall/portal/scenery rotation overflow. |
| Frame index | `frame_oob=0` for every nibble | The frame fields decode in range. |
| `census render --objects` (81 maps, default 960x600 view at map centre) | `sum_objects_drawn=3293, sum_objects_culled=22253, sum_objects_skipped=494, sum_object_fallbacks=13` (all `object_fallbacks_parse`), `sum_objects_overflow=0, sum_objects_field_error=0`; ground layer unchanged (`sum_tiles_culled=278782`, `maps_blank=10`, `sum_distinct_overflow=0`) | Object fallbacks on 3 maps, all caused by the B-101 parse bucket. The 4096-object collection buffer never overflows. `sum_fallback_draws=13` counts only those object fallbacks; ground tiles still have 0. |

A rendered `--objects` frame was checked visually (kept outside git only). Walls, portals, scenery and flat objects sit correctly on the ground layer, in the right draw order. Roofs and lighting are excluded by design (separate layers).

## 7. UAP / HighRes differences
- The `.art` **container format is unchanged** by UAP 2.0.2 / HighRes 1.5. The UAP/HighRes art dats
  (`ArcanumXAnims*`, `ArcanumXRaces`, `ArcanumZHighRes`, `ArcanumZHighResBorders`) are ordinary DAT archives
  (SA-01) holding ordinary `.art` payloads; they add/override art, not fields.
- HighRes 1.5 targets the 960×600 (or 800×600) UI. The *specific* claim that it overrides **Interface,
  Facade, Roof and border** art and that only `width`/`height`/`frameCount` change is **not measured here**
  (no `.art` payloads were inspected on this box, §Sources) — treat it as an **SA-11/SA-20 spike pending
  validation** (**to verify on user data (Mac)**, B-053 / spike A1 cross-ref), not an established fact. What
  *is* established from the container format is the weaker, sufficient statement for B-009: the UAP/HighRes
  art lives in ordinary DAT archives holding ordinary `.art` payloads (same header/codec), so the decoder
  needs no change regardless of which AID ranges HighRes actually replaces — that mapping is SA-11/SA-20
  territory.
- HighRes `PreloadLimit 60` / `BroadcastLimit 20` are a **memory policy, not a preload mandate** (D-034);
  what they actually cache is SPIKE B-044. The decoder stays lazy regardless.

## 8. VIM1S lean impl notes (per perf-budget.md, D-034)
- Decode **on demand**: open the archive read-only (mmap where safe, SA-01), inflate the single entry, decode
  only the direction(s)/frame(s) needed this tick. Never preload a whole `.art` or a whole archive.
- Keep decoded frames in the **LRU decoded-art cache** (~96 MB budget, keyed by AID); evict LRU; count evicts
  in `--stats`. Store 8-bit indices + the 256-entry palette (≈1 byte/pixel) and convert to ARGB at blit, or
  cache a small converted tile — do not keep all 8 rotations when one faces the camera.
- RLE decode is a tight byte loop (no FPU) — cheap on in-order A35. BGRA→ARGB is a per-palette (256-entry),
  not per-pixel, conversion; do it once when the palette block is first read.

## 9. Implementer acceptance tests (synthetic fixtures — no game data)
Build these byte buffers in a unit test; all values invented, derived only from §2–§5.
The eight-direction Static fixture below tests an invented layout, not the unverified retail storage rule.

**T-ART-1 — static, 1 palette, 1 frame per direction, uncompressed (2×2).**
Use an invented Static fixture with the structural rotation count of 8, one palette block, and one raw
2×2 frame in **each of 8 directions**. Each direction total is 4 B; all 8 frame headers (224 B total)
precede all 8 blobs (32 B total). Header 132 B + palette 1024 B + headers 224 B + blobs 32 B = **1412 B**.
Expect: 8 stored directions, 8 frames total, exact file consumption and correct synthetic palette lookup
for each frame. The fixture may use identical invented blobs, but that does **not** assert that real Static
directions are identical. A decoder that counts only one stored direction must fail this acceptance case.
`tests/test_fmt_art.c:t_art_1` is now this eight-direction fixture (B-067/D-057), joined by a
Static-multiframe regression that fails on the old Static⇒1 walk.

**T-ART-2 — RLE run + literal (one 8-px row).**
Frame `width=8,height=1`; `dataSize=7` (< 8 ⇒ RLE, and compressed < raw). Blob: `04 07` (run: 4×index 7),
`82 09 0A` (literal bit7 set, count 2: indices 9,10), `02 0B` (run: 2×index 11) → decoded
`07 07 07 07 09 0A 0B 0B`. Expect exactly 8 indices; assert run/literal handled and that the decoder stops
after exactly `width × height` indices with no over-read (checked reads, §5).

**T-ART-3 — 8-direction critter shape.**
`flags=0x2`, `frameCount=2`, so 8×2 = 16 frame headers before any pixels; `dataSize[0..7]` each = sum of its
two frames' blob sizes. Assert the reader consumes all 16 headers first, then 16 blobs **in the same order as
the headers**, and that `EffectiveRotationCount == 8`. This fixture stays interleave-neutral (counts only);
the engine-side `(dir,frame)` → index mapping is rotation-major per §1/ARC-14 and is pinned separately in
`tests/test_art_interleave.c`.

**T-ART-4 — absent palette slots.**
`paletteId=[7,0,4,0]` ⇒ exactly **2** palette blocks present (slots 0 and 2), 2048 B total; slots 1 and 3
consume no bytes. Assert palette block count = count of non-zero ids and that frame headers begin right after
the second block.

## 10. Aggregate checks to run on the user's Mac data (B-053)
Run on the Mac where the DATs live (`~/arcanum-native-port-data/`) with a throwaway `/tmp` script kept
**outside the repo**; emit **only** the aggregates below (counts / histograms / sizes) — never `.art` bytes,
pixels, or palettes into git. Each check validates a specific claim above.
1. **Header size / parse** — for every `.art` across all archives, assert the 132-B header parses and the
   file length equals `132 + Σ(present palette blocks)×1024 + (k×frameCount)×28 + Σ frame-header data_size`, where **non-Static** files use `k = 8` (the eight-direction walk, D-057) and **Static** files use the candidate `k ∈ 1..8` search of §12.1. Non-Static mismatches stay a separate B-068 probe (H-ART-2).
   Report: files scanned, parse failures (**expect 0**), byte-accounting mismatches (**expect 0**). (§1–§5)
2. **`rotationCount` field** — histogram of the `0x08` field across all files; expect it constant `== 8`
   (B-054 histogram, §2.2). Report the count of exceptions, without filenames.
3. **Rotation derivation** — cross-tab `flags & Static` vs the count of directions that carry non-zero
   `dataSize[d]`; expect 8 populated directions for both Static states (B-054, §2.1–§2.4).
   Report exception counts. The prior Static⇒1 expectation is withdrawn.
4. **`flags` low bits** — histogram of `Static/Critter/Font` bit combinations (how many of each); feeds A3.
5. **`frameRate` / `frameCount`** — min/max/mean + histogram (confirms "typ. 8 or 15", §2).
6. **Palette slots** — histogram of the count of non-zero `paletteId[s]` per file (distribution over 1..4);
   confirms §3 "typical art = slot 0 only, multi-slot = recolour". Report files with 0 slots.
7. **Pixel codec mix** — per frame, count `dataSize == width×height` (raw) vs `<` (RLE); report the ratio and
   any frame where `dataSize > width×height`. The provisional B-054 walk reported **2 oversized frames**
   (§12 check 7), so this is **not** yet zero; **expect 0 only after the B-067 corrected walk** — any
   residual would break §5 and is a B-068 probe.
8. **Frame dims** — min/max/mean of `width`/`height` (sizing the decoded-art LRU budget, §8).
9. **`paletteData1`/`paletteData2`** (resolves **A4**) — are the 8 samples per array constant across all
   files, per-file constant, or varying? Report per-slot min/max/distinct-count only (no colour values that
   could reconstruct art). If constant ⇒ document as fixed; if varying ⇒ keep as opaque round-trip bytes.

## 11. Spikes (unknowns + how to resolve)
| ID | Unknown | Method |
|---|---|---|
| A1 | `TAB_PALETTE_OVERRIDE/MASK/ORIGINAL` → which file palette slot; HighRes AID ranges | Observe a recoloured critter under Proton; dump the AID + palette slot used; cross-ref SA-11 |
| A2 | Exact use of per-frame `deltaX/deltaY` (walk advance vs draw offset) | Step a walk animation frame-by-frame under Proton; measure on-screen travel vs delta values |
| A3 | Static stored-blob direction count measured: `k=1:8888`, `k=3:2` (directions non-identical: headers_identical=0, blobs_identical=0, all_identical=0); 423 Static files have no closing `k∈1..8` (§12.3). Direction equality settled (distinct). Runtime direction use (which direction is drawn for Static art) and Font glyph→frame mapping remain **OPEN** | Needs Proton observation, render comparison, and SA-11 UI font layout (B-073) |
| A4 | Opaque palette arrays `paletteData1`/`paletteData2`: cross-file variation established (B-054). Semantics and runtime use remain **OPEN** | Needs Proton observation / memory dump |
| A5 | Static stored-blob direction count **measured** (B-076/B-068, §12.2/§12.3): `k=1:8888`, `k=3:2` (H-ART-1 confirmed, count ≠ 8 populated totals); 423 no-`k` Static files, 12 non-static mismatches, and 2 oversized frames profiled in §12.3. **Closed** with measured facts for stored-count derivation; residuals profiled | B-076 derived-`k` reader landed; B-068 probe aggregates folded in §12.3 |
| A6 | On-disk frame/rotation interleave: **resolved for the engine as rotation-major** (ArcNET `ArtFormat`, §1/ARC-14; mapping centralized in `arc_art_frame_index`, pinned by `tests/test_art_interleave.c`). Censuses cannot distinguish the candidates (byte-count invariant under slot relabeling) | Original-engine render comparison of a multi-direction critter sprite stays an `[!]` residual (owner-blocked); a contradiction would only touch `arc_art_frame_index` + this spec |

> **A6 accessor note (resolved, ARC-14).** The reader keeps addressing frames by **file-order index** `[0, storedBlobDirections × frameCount)` — the header/blob walks stay interleave-agnostic. The engine-side `(rotation, frame) → file-index` mapping now exists: `arc_art_frame_index()` (`src/fmt/art.{c,h}`, rotation-major per §1, `ARC_FMT_ERANGE` on out-of-range). `paletteData1`/`paletteData2` (0x24/0x64) stay opaque 32-byte round-trip regions pending A4.

## 12. Byte-truth (B-054, real install)

Evidence: Mac, PR #29 build, `arcport-fmt census all`, retained outside git in the box's
`/workspace/arcanum-spike/b054-all.txt` (D-056). Scope: **15502 resolved ART files**; no all-layers result
is claimed. The checks ran under the old Static counting rule, so frame-derived statistics are provisional.

| Check | Aggregate observation | Consequence for the spec |
|---|---|---|
| 1, parse/accounting | 15502 files; 0 header parse failures; `byte_accounting_mismatches=9326` | Header parsing alone passes; exact byte consumption fails. 9326 = 9313 Static + 13 non-static (§2.4). |
| 2, rotation field | 8:15502 | Confirms the constant 8 in this installed set. |
| 3, populated directions | (Static clear, 8):6189; (Static set, 8):9313; old-rule failures=9313 | Contradicts Static⇒1; correct §1/§2/§4/§5 and T-ART-1 to count 8 stored directions. |
| 4, low flag bits | 0:4355, 1:9278, 2:1834, 5:35 | Static total = 9278+35 = 9313, including 35 Static+Font files; runtime flag meaning remains open. |
| 5, rate/count | frameRate 5–30, mean 9.327 (8:9555, 10:2133, 15:579); frameCount 1–639, mean 6.754 | 8 is most common; 8/15 are examples, not an allowed-value restriction. |
| 6, palette count | 1:7607, 2:1783, 3:21, 4:6091; 0 files without palettes | Compatible with up to 4 blocks; a single block is the largest group, not a majority. Slot identity/recolour semantics are unverified. |
| 7, frame sizing | raw=2058, RLE-sized=443989, oversized=2; raw ratio 0.004614 | These are size classifications under the old walk, not successful pixel-decode counts. Two frames contradict the old zero-oversized expectation; cause open. |
| 8, dimensions | 446049 observed frame headers; width 1–3840 (mean 50.064), height 1–2160 (mean 69.082) | Provisional sizing evidence; re-measure with the corrected Static walk. |
| 9, opaque arrays | array1 constant within 9180 files, array2 within 13825; per-slot distinct counts 1100–1123 and 125–1609 respectively | Arrays vary across files; retain opaque regions. Does not resolve their semantics (A4). |

**Historical D-057 re-run gate — superseded by §12.1/B-076:** the eight-direction walk was tried and
failed. The current gate requires a measured stored-blob count and zero unexplained Static parse/accounting
failures in checks 1/3; B-067 remains open. The earlier expectation was that
the 9313 Static accounting mismatches and old-rule direction failures would disappear with eight stored
directions. That expectation failed. The 13 non-static mismatches and 2 oversized frames from B-054 remain
named B-068 carryovers; recompute frame/codec aggregates after B-076 and report all residual failures.

**Mac spec probe (B-068):** determine why **13 non-static files** fail byte accounting and why **2 frames**
are oversized; test whether the eight Static directions have identical totals, headers, blobs or decoded
pixels (report equality counts only, never values/pixels). Resolve A6 frame/rotation interleave using
multi-frame direction comparisons and the original under Proton; populated-direction totals alone cannot
resolve it. Probe Static/Font runtime direction use and glyph mapping (A3), and the opaque-array semantics
(A4). Static duplication, correct frame interleave, palette colours/transparency, row order and successful
raw/RLE decode are **not established** by these aggregate header/size checks.

### 12.1 B-067 re-run (real install, post-D-057 reader fixes) — ART **NOT closed**

Evidence: Mac real-install `arcport-fmt census all` **re-run after the D-057 reader fixes** (8-direction
Static walk + PRO `0x77` version); aggregate output retained outside git in the box's
`/workspace/arcanum-spike/b067/all.txt` (counts/histograms only, no filenames/bytes copied here). Scope: the
same **15502 resolved ART files**.

| Check | Aggregate observation (post-D-057) | Consequence for the spec |
|---|---|---|
| 2, rotation field | `8:15502` (unchanged) | `rotationCount` constant 8 holds. |
| 3, populated directions | **0 failures**; `(Static clear, 8):6189`, `(Static set, 8):9313` | Both Static states carry 8 populated `dataSize` totals — the check-3 Static gate is now clean (the stated D-057 goal). |
| 1, parse/accounting | **still fails**: `parse_failures=9313` (error −2) **+** `byte_accounting_mismatches=9326` | The 8-direction walk reports truncation (error −2); the frame-header vs blob phase is unverified: the 9313 Static files fail to parse outright; the 9326 accounting mismatches persist. |

So D-057 made the eight populated `dataSize` totals (check 3) pass, but it **did not close check 1** — it
moved the Static failure from an accounting mismatch to an outright **parse failure (error −2)** on exactly
the **9313 Static files**. The D-057 gate for B-067 (ART checks 1/3 → 0 unexplained Static-accounting
failures) is **not met**. **B-067 is NOT closed for ART.**

**UNVERIFIED hypotheses (spec-level):**
- **H-ART-1 (most plausible) — Static art stores fewer frame-header+blob directions than its 8 populated
  `dataSize` totals imply.** The header advertises `rotationCount=8` and 8 non-zero per-direction totals
  (§2.3), but the 8-direction reader reports truncation (error −2) on the 9313 Static files.
  This may arise during frame-header validation or blob-size validation; the aggregate does not distinguish
  them. Neither the withdrawn Static⇒1 walk nor the D-057 Static⇒8 walk closes accounting: the *populated-total count* (8) and the *stored-blob direction count* may be
  different quantities for Static. This questions the current `src/fmt/art.c` (`rotations=8` hard-coded).
- **H-ART-2** — the **13 non-static** mismatches (`9326 − 9313`) are the B-054 residual (§2.4), independent
  of the Static walk; still a B-068 probe.

**Concrete next measurement (B-068, aggregate-only, Mac):** for every Static `.art`, find the stored-blob
direction-count candidate `k ∈ 1..8`: bounds-check the first `k×frameCount` frame headers in file order,
then sum their `data_size` fields (not the eight header direction totals). Test
`132 + Σ(present palettes)×1024 + k×frameCount×28 + Σ(candidate frame-header data_size) == fileLen`.
Histogram all closing `k` values, including no-match and multiple-match counts; do not select the smallest
match as a proven direction count. This test does not depend on A6 interleave. (Counts only, no bytes.) Cross-tab `k` against the 8 populated `dataSize` totals (how many are non-zero
vs how many directions are actually stored; are the stored directions' headers/blobs equal — equality counts
only). That histogram pins the real Static storage rule so the reader can derive the blob-direction count
from byte-accounting instead of a hard-coded 8 (**impl B-076**).

**Impl landed (B-076, PR branch `m3/b075-b076`, Role: impl).** `src/fmt/art.c` no longer hard-codes 8 stored
blob directions for Static art. For a Static file it derives the stored direction count `k ∈ 1..8` as the
**unique** value whose first `k×frameCount` frame headers + their blobs (file order) close byte accounting
exactly at EOF (`132 + Σ present-palette blocks + k×frameCount×28 + Σ those frame-header dataSize == fileLen`);
because the layout end is strictly increasing in `k`, at most one `k` closes, except when `frameCount == 0`
where every `k` ties. No closing `k`, or an ambiguous tie, is a parse failure with a distinct error code
(`ARC_FMT_EDIRS`). Non-Static art is unchanged (8 directions, lenient trailing). The file-order frame index is
kept; no `(rotation,frame)` accessor is added (A6 still open). `arcport-fmt census art` reports a per-Static
closing-`k` histogram (keys 0 = none, 1..8 = unique, 9 = ambiguous) and separates Static vs non-Static
accounting mismatches (B-068 input). T-ART Static fixtures/tests were realigned (k=1, k=8, no-closing-`k`,
ambiguous). The Mac census re-run is folded in at **§12.2**; **B-076 is done under the amended scope
in §12.2; B-067 stays open** (423 Static residual → B-068).

### 12.2 B-076 re-run (real install, post-B-075/B-076 reader fixes) — ART Static accounting mostly closed

Evidence: Mac real-install `arcport-fmt census all` **re-run after the B-075/B-076 reader fixes** (object
`0x77` acceptance + Static blob-direction count derived from byte accounting; PR #45 merged to main
`3fe788d`); aggregate output retained outside git in the box's `/workspace/arcanum-spike/b075/all.txt`
(counts/histograms only, no filenames/bytes copied here). Scope: the same **15502 resolved ART files**.

| Check | Aggregate observation (post-B-076) | Consequence for the spec |
|---|---|---|
| 2, rotation field | `8:15502` (unchanged) | `rotationCount` constant 8 holds. |
| 3, populated directions | **0 failures**; `(Static clear, 8):6189`, `(Static set, 8):9313` | unchanged — both Static states still carry 8 populated `dataSize` totals. |
| 1, parse/accounting | **`parse_failures` 9313 → 423** (all error −9 `ARC_FMT_EDIRS`); **`byte_accounting_mismatches` 9326 → 435** (`static_mismatch=423`, `nonstatic_mismatch=12`) | The derived-`k` walk closes Static accounting for **8890 of 9313** files; the 423 that close at no `k∈1..8` are now the precise `ARC_FMT_EDIRS` bucket (no unique stored-direction count), not an undifferentiated truncation. |
| 7, pixel codec mix | `raw=1488`, `rle=443716`, **oversized=2** (error −5) | 2 oversized frames reappear under the derived-`k` walk (matching B-054; the D-057 Static truncation had hidden them). B-068 carryover. |

**Static closing-`k` histogram (over the 9313 Static files):** `k=1: 8888`, `k=3: 2`, **no closing `k`
(none): 423** (mean 0.955, distinct 3). So for **8888 Static files a single stored blob direction (`k=1`)
closes byte accounting exactly**, and 2 close at `k=3`. This is the **measured** stored-blob direction count:
**H-ART-1 is confirmed in direction** — the stored frame-header+blob direction count is **not** the 8
populated `dataSize` totals (§2.3); for Static it is overwhelmingly **1**. The populated-total count (8) and
the stored-blob direction count are different quantities, as H-ART-1 predicted. (This measures the stored
count only; frame/rotation interleave A6, Static/Font runtime direction use A3 and pixel decode remain open.)

**Open — the 423 no-`k` Static files (named observation; UNVERIFIED hypotheses only):** 423 Static files
close at **no** `k∈1..8`, so B-076's `ARC_FMT_EDIRS` fires. Candidate causes are **UNVERIFIED** and must not
be acted on without a Mac probe: (a) a present-palette-block count or per-frame `dataSize` the walk mis-sums;
(b) a Static layout the single-`k∈1..8` model does not cover. In general, `frameCount == 0` at exact EOF yields an ambiguous tie; remaining bytes yield no-`k`.
Neither zero-frame outcome explains this residual:
the histogram bucket is none (0), not ambiguous (9), and the retained census minimum `frameCount` is 1.
B-068 distinguishes the remaining hypotheses (closing-`k` cross-tab vs `frameCount` / palette count, counts only).

**12 non-static mismatches (was 13):** `nonstatic_mismatch=12` — the B-054/B-067 residual (§2.4, H-ART-2),
one fewer than B-054's 13; still a B-068 probe, never silently waived.

**Gate (B-076 acceptance scope amended, D-072):** B-076 is done for the derived-`k` reader change,
synthetic fixtures and aggregate re-run with every residual reported. This replaces its original zero
unexplained Static-failure acceptance requirement; the 423 no-`k` files transfer explicitly to B-068.
The walk closes Static accounting for 8890/9313 files and reports the remainder as `ARC_FMT_EDIRS`.
The B-067 gate (ART checks 1/3 → 0 unexplained Static-accounting failures) is **not yet met** (423 residual). **B-067 stays open** pending
the B-068 probe of the 423 no-`k` files, the 12 non-static mismatches and the 2 oversized frames.

**B-101 reader rule (D-117, decided 2026-11-01, Role: spec):** the 423 no-closing-`k` Static files are not rejected any more. They follow ArcNET `ArtFormat.cs` `ParseCore` (lines 134-195): Static art stores exactly **one** direction (`EffectiveRotationCount = 1`). The reader takes `frameCount` frame headers and then `frameCount` blobs in file order, and ignores any trailing bytes.
- (1) Unchanged: if exactly one `k∈1..8` closes byte accounting, the reader uses it (8888 at `k=1`, 2 at `k=3`).
- (2) New: if no `k` closes but the `k=1` layout fits inside the file, the reader opens the file with `rotations=1`. It records the remainder in `trailing` and sets a "static lenient" marker. This is not a failure.
- (3) A file whose `k=1` layout overruns the file stays a failure, `ARC_FMT_ETRUNC`. The `frameCount == 0` tie stays `ARC_FMT_EDIRS`.
- The census must report the new bucket split: lenient count, trailing-byte histogram, overrun count, and per-frame decode check of each lenient frame (pixel decode fills `width×height` exactly within `dataSize`).
- Then rerun `census objart` and `census render --objects`. Expected, UNVERIFIED: the 2669 object parse failures and 13 object fallbacks drop.
- Whether the original engine draws these files the same way is UNVERIFIED (A3 stays open). The rule is adopted because ArcNET's reader is the only firm source and draws them this way.

**Impl note (B-101, Role: impl, branch `m3/b101-art-static-k1`, D-117/D-118):**
Implemented D-117 reader rule in `src/fmt/art.c`:
1. Static closing $k \in 1..8$ (exact byte accounting at EOF) unchanged (`rotations=k`, `static_lenient=0`, `trailing=0`).
2. When no closing $k$ exists and `frameCount > 0`: if the $k=1$ layout (`frameCount` headers + blobs) fits within the file (`end <= len`), `arc_art_open` opens successfully with `rotations=1`, sets `a->trailing = len - end`, and marks `a->static_lenient = 1`.
3. If the $k=1$ layout overruns the file: returns `ARC_FMT_ETRUNC`.
4. If `frameCount == 0`: returns `ARC_FMT_EDIRS`.
Non-Static behavior is unchanged (`rotations=8`, lenient trailing). Integer overflow guards on 32-bit and 64-bit frame counts and byte offsets preserved.
Extended `arc_art_probe` (`src/fmt/art.{c,h}`) and `census art --probe` / `census probe-art` (`tools/arcport-fmt/census.c`) with aggregate-only diagnostic buckets:
- `static_lenient` count and `trailing_256` histogram;
- `static_overrun_k1` count, `overrun_bytes_256` histogram, count where `sum(header data_size[0..7]) == len - pixel_off(k=1)`, count with oversized frames (`data_size > w*h`), and `palette_blocks` histogram;
- `static_zero_frames` count;
- Frame decode check over all lenient files and closing-$k$ Static files via `arc_art_decode_blob` into a scratch buffer: `lenient_frames_total`, `lenient_frames_decode_ok`, `lenient_frames_decode_fail` (by error code), `closing_frames_total`, `closing_frames_decode_ok`, `closing_frames_decode_fail`.
Split `census art` error buckets: former `EDIRS` parse failures split into `EDIRS` (-9) and `ETRUNC` (-2) as returned.
Updated `census objart` (`tools/arcport-fmt/objart.c`) to track and report `static_lenient` objects total and per nibble.
All real-data expectations marked [UNVERIFIED] pending Mac run (expected: the 423 Static parse failures drop to 0 or split between lenient and overrun; 2669 object art parse failures drop; 13 object fallbacks drop).

**B-101 real-install results (D-119, Role: spec):** these results come from a Mac real-install run on 2026-11-01 at the merged B-101 head `8474ec0` (PR #96, merge `19a040f`). Only aggregates are kept, outside git.
- `census art --probe`: of the 423 no-closing-`k` Static files, `static_lenient=423`, `static_overrun_k1=0` and `static_zero_frames=0`. The trailing bytes range from 1 to 14080 (256-byte buckets: 259 files under 256 bytes, the rest spread up to 14080).
- An earlier reading was wrong. The §12.3 `remaining_bytes_256` bucket `0:262` means "fewer than 256 bytes remain". It does not mean "no `k` fits".
- Decode check: all 847 lenient frames decode (`lenient_frames_decode_ok=847`, fail 0). Of the closing-`k` Static frames, 55092 of 55094 decode. The 2 failures match the 2 known oversized frames of check 7 (`-5`). This match is UNVERIFIED because of the B-102 decode-check scratch finding.
- `census art`: `parse_failures=0` over 15502 files. Check 1 still lists 435 byte-accounting mismatches (423 lenient Static plus 12 non-Static with trailing bytes). These are accounting observations, not open failures.
- `census objart`: `static_lenient total=2669` (walls 606, portals 38, scenery 142, items 400, eye candy 1483). `parse_ok` now equals `file_exists` for every nibble and `distinct_parse_fail_files=0`. Unchanged: 1 absent container key and 1 invalid art type.
- `census render --objects` (81 maps): `sum_objects_drawn=3303` (was 3293), `sum_object_fallbacks=0`, `maps_with_fallbacks=0` and `sum_fallback_draws=0`. Every visible object and ground tile in the 81 default views now draws from real art. The run took 8.6 s with 48 MB max RSS.
- The §12.2 Static accounting gap is closed for the reader. Engine-side semantics of the trailing bytes stay UNVERIFIED (A3).

**Probe diagnostics note (B-102, D-122, Role: impl):**
Tool diagnostics updated in `arc_art_probe` and `census art --probe` (reader and render unchanged):
- `arc_art_probe` sums all frames in the Static $k=1$ overrun walk rather than breaking at the first overflowing frame, reporting true `static_overrun_bytes`; checks `tab > len` before `frame_count == 0` (matching `arc_art_open` order); and performs bounds checks without 32-bit `size_t` overflow.
- In `census art --probe`, frame decode checks reallocate scratch whenever `!scratch || px > scratch_cap` so 0x0 first frames do not leave `scratch == NULL` for subsequent non-empty frames. Added `closing_fail_oversized` tracking decode failures on frames flagged by check 7 (oversized).

**B-102 real-install results (D-123, Role: spec):** Mac real-install run 2026-11-01 at the merged B-102 head `229a9b1` (PR #100, merge `587fd53`); aggregates only, kept outside git.
- `census art --probe`: `closing_frames_total=55094`, `closing_frames_decode_ok=55092`, `closing_frames_decode_fail=2`, **`closing_fail_oversized=2`**. Both closing-`k` decode failures are exactly the 2 check-7 oversized frames, so the B-101 match is now **verified** (no scratch artefact). Lenient frames: 847/847 decode. With the full-sum overrun walk, `static_overrun_k1=0` and `static_lenient=423` are unchanged; `oversized_frames=2`, `files_with_oversized=2`.
- `census art`: `parse_failures=0` over 15502 files; check 1 still 435 byte-accounting mismatches (423 lenient Static + 12 non-Static); check 7 `raw=2062 rle=443989 oversized=2`.
- `census objart`: `total_objects=277258`, `drawn_objects=266838`; `parse_ok == file_exists` for every nibble (unchanged from B-101).
- `census render --objects` (81 maps): `sum_fallback_draws=0`, `sum_object_fallbacks=0`, `maps_with_fallbacks=0`, `sum_objects_drawn=3303` (unchanged); 8.6 s, 50 MB max RSS.
- Disclosure: stdout+stderr of plain `census art`, `--probe`, `objart` and `render --objects` contain **0** path separators or `.art`/`.sec`/`.mes` hits without any post-filtering (the `paths=[...]` output is gone).

**Accounting residual classification (ARC-14, audit #11):** the **435 check-1 byte-accounting mismatches**
are not decode failures and are independent of the A6 interleave (relabeling file-order slots changes no byte
counts): **423** are Static files opened leniently under the D-117 k=1 rule (trailing bytes 1..14080 B; the
recorded minimum is 1) and **12** are non-Static files whose walk leaves fewer than 256 unconsumed bytes each
(`remaining_bytes_256` bucket `0` covers 0..255 bytes — the "all 12 have 0 remaining bytes" reading in the
§12.3 row above repeats the bucket-vs-exact misreading already corrected in §12.2; an exact-0 remainder at
k=8 would have closed accounting, so these carry a small nonzero trailing residual) while balancing under no
`k∈1..8`. Frame-decode evidence covers the Static populations only: 847/847 lenient frames and 55092/55094
closing-k Static frames decode, the 2 failures being exactly the check-7 oversized frames (see the robustness
fixtures in `tests/test_art_interleave.c`); the census records no per-frame decode counters for the 12
non-Static mismatch files. The residual stays tracked under B-068 as census observations; a per-file
byte-level explanation of the trailing bytes is `[!]` owner-blocked (real data).

### 12.3 B-068 probe results (real install, Mac census probe) — ART probe aggregates

Evidence: Mac reference install `arcport-fmt census probe` run 2026-10-31 at main `026f847`; aggregate output retained outside git in `/workspace/arcanum-spike/b068/probe.txt` (counts/histograms only, no filenames or bytes copied here). Scope: **15502 resolved ART files** (**9313 Static**, **6189 non-Static**).

| Probe check | Aggregate observation | Consequence for the spec |
|---|---|---|
| Overall counts | `files=15502, static=9313, nonstatic=6189, static_no_closing_k=423, nonstatic_mismatch=12` | Static and non-static split confirmed; 8890 Static close at k=1 (8888) or k=3 (2); 423 Static files close at no k∈1..8; 12 non-static files fail byte accounting. |
| Oversized frames | `oversized_frames=2, files_with_oversized=2` | Exactly 2 files contain 1 oversized frame each (`dataSize > width × height`). |
| Static k>1 equality | `static_k_gt_1 files=2, headers_identical=0, blobs_identical=0, all_identical=0` | For the 2 Static files with k=3, stored directions are **not** duplicate copies: frame headers and blobs differ across directions. |
| 423 no-k Static `frameCount` | `n=423, min=1, max=32, mean=2.002, distinct=12`: `1:359, 2:26, 3:6, 4:4, 7:6, 10:10, 15:3, 16:2, 23:2, 25:3, 30:1, 32:1` | Overwhelmingly `frameCount=1` (359/423 = 84.9%); minimum is 1 (zero-frame tie hypothesis refuted). |
| 423 no-k Static `palette_blocks` | `n=423, min=1, max=2, mean=1.009, distinct=2`: `1:419, 2:4` | Palette block count is almost exclusively 1 (419/423 = 99.1%); 4 files have 2 blocks. |
| 423 no-k Static `remaining_bytes_256` | `n=423, min=0, max=14080, mean=1463.981, distinct=28`: `0:262, 256:9, 512:1, 1024:2, 1536:1, 1792:5, 2048:2, 2304:2, 2560:7, 2816:11, 3072:28, 3328:21, 3584:28, 3840:13, 4096:14, 6912:2, 7168:1, 8704:1, 9472:2, 9728:1, 10240:1, 10496:1, 10752:1, 11776:1, 12544:1, 13568:3, 13824:1, 14080:1` | 262 files (61.9%) have 0 remaining bytes at candidate stop (candidate lengths consumed file exactly, but failed k∈1..8 match); 161 files have unconsumed trailing bytes up to 14080 B. |
| 12 non-static mismatches | `frameCount`: `n=12, min=7, max=20, mean=14.333, distinct=5`: `7:2, 12:1, 15:2, 16:6, 20:1`; `palette_blocks`: `n=12, min=1, max=4, mean=1.250, distinct=2`: `1:11, 4:1`; `remaining_bytes_256`: `0:12` (all 12 have 0 remaining bytes) | All 12 non-static mismatch files consume all bytes (remaining bytes = 0); failure is in byte-accounting balance. |

**Closing-`k` vs `frameCount` cross-tabulation summary:**
- `closing_k = 0` (435 files total = 423 no-k Static + 12 non-static mismatches):
  `(0,1)=359, (0,2)=26, (0,3)=6, (0,4)=4, (0,7)=8, (0,10)=10, (0,12)=1, (0,15)=5, (0,16)=8, (0,20)=1, (0,23)=2, (0,25)=3, (0,30)=1, (0,32)=1`.
- `closing_k = 1` (8888 Static files):
  `frameCount` spans 1..639 with distinct count 124. Overwhelmingly `frameCount=1`: `(1,1)=7741` (87.1% of k=1 files). Other counts: `(1,2)=239, (1,3)=81, (1,4)=16, (1,5)=15, (1,6)=13, (1,7)=120, (1,8)=3, (1,9)=36, (1,10)=20, (1,11)=4, (1,12)=7, (1,13)=6, (1,14)=27, (1,15)=110, (1,16)=32, (1,17)=2, (1,18)=6, (1,19)=13, (1,20)=22, (1,21)=8, (1,22)=3, (1,23)=5, (1,24)=5, (1,25)=3, (1,26)=1, (1,27)=1, (1,28)=4, (1,29)=1, (1,30)=31, (1,31)=6, (1,32)=2, (1,33)=4, (1,34)=4, (1,36)=1, (1,37)=2, (1,38)=4, (1,39)=1, (1,40)=5, (1,42)=7, (1,43)=2, (1,44)=2, (1,45)=3, (1,46)=1, (1,47)=2, (1,50)=1, (1,51)=2, (1,52)=2, (1,53)=1, (1,54)=1, (1,55)=2, (1,56)=5, (1,58)=4, (1,59)=1, (1,60)=4, (1,62)=1, (1,63)=7, (1,64)=43, (1,65)=1, (1,66)=4, (1,67)=1, (1,68)=2, (1,69)=4, (1,70)=2, (1,71)=2, (1,72)=2, (1,73)=3, (1,74)=1, (1,75)=2, (1,77)=1, (1,78)=1, (1,79)=1, (1,80)=8, (1,81)=4, (1,82)=2, (1,83)=1, (1,84)=2, (1,85)=1, (1,87)=2, (1,90)=4, (1,92)=1, (1,93)=1, (1,95)=1, (1,96)=9, (1,99)=2, (1,102)=1, (1,103)=2, (1,104)=1, (1,105)=1, (1,106)=1, (1,107)=1, (1,111)=1, (1,115)=1, (1,116)=1, (1,119)=1, (1,126)=1, (1,128)=1, (1,130)=1, (1,131)=1, (1,132)=1, (1,134)=1, (1,135)=2, (1,140)=1, (1,142)=1, (1,143)=1, (1,144)=1, (1,145)=1, (1,146)=1, (1,153)=1, (1,155)=1, (1,159)=2, (1,168)=1, (1,169)=2, (1,171)=1, (1,172)=1, (1,173)=1, (1,175)=2, (1,176)=1, (1,177)=2, (1,184)=2, (1,187)=1, (1,190)=1, (1,192)=3, (1,194)=1, (1,197)=1, (1,203)=1, (1,209)=1, (1,219)=1, (1,223)=1, (1,225)=35, (1,228)=1, (1,238)=1, (1,242)=3, (1,243)=1, (1,244)=2, (1,251)=1, (1,252)=1, (1,255)=1, (1,256)=6, (1,260)=1, (1,264)=1, (1,265)=1, (1,266)=1, (1,274)=2, (1,276)=1, (1,280)=1, (1,303)=1, (1,313)=1, (1,317)=1, (1,323)=1, (1,324)=1, (1,334)=1, (1,342)=1, (1,369)=1, (1,370)=1, (1,371)=1, (1,394)=1, (1,429)=1, (1,473)=1, (1,478)=1, (1,639)=1`.
- `closing_k = 3` (2 Static files):
  `(3,1)=2` (both have `frameCount = 1`).
- `closing_k = 8` (6177 non-Static files):
  `frameCount` spans 1..31 with distinct count 26: `(8,1)=867, (8,3)=1, (8,4)=209, (8,5)=814, (8,6)=60, (8,7)=521, (8,8)=502, (8,9)=458, (8,10)=1927, (8,11)=211, (8,12)=108, (8,13)=78, (8,14)=216, (8,15)=53, (8,16)=36, (8,17)=6, (8,18)=7, (8,19)=65, (8,20)=9, (8,21)=8, (8,22)=1, (8,23)=4, (8,25)=5, (8,27)=1, (8,29)=6, (8,31)=4`.

**Spike resolution status (A3, A4, A6):**
- **A3 (Static stored directions & Font mapping):** Equality check for `k>1` Static files settles that stored directions are non-identical (`headers_identical=0, blobs_identical=0, all_identical=0`). Direction equality is closed as **distinct**. Runtime direction use (which direction the engine draws for Static art) and Font glyph→frame mapping remain **OPEN** (needs Proton observation, render comparison, SA-11 B-073).
- **A4 (Opaque palette arrays `paletteData1`/`paletteData2`):** Semantics of the two 32-byte arrays remain **OPEN** (needs Proton observation / memory dump).
- **A6 (Frame/rotation interleave):** **PARTIALLY SETTLED — engine side resolved (ARC-14, §1); retail real-data residual open (ARC-37 correction of this status line).** The earlier "ARC-28 audit" wording here claimed the `arcfmt` ART reader exposes NO `(rotation, frame)` accessor — that was and is wrong: `arc_art_frame_index()` (`src/fmt/art.c:179`, declared `src/fmt/art.h`) has existed since ARC-14, resolves `(stored_dir, frame)` **rotation-major, frame-minor** per §1 (`ARC_FMT_ERANGE` on out-of-range pairs), is the accessor all three render call sites use (`src/scene/scene.c:644`, `:859`, `:1382`), and is pinned against the frame-major candidate by `tests/test_art_interleave.c`. The reader's header/blob walks themselves stay **file-order/interleave-agnostic** — per §1 only `arc_art_frame_index` and this spec commit to rotation-major, not the byte walks. What remains OPEN is the `[!]` real-data residual (§1): the §12.2/§12.3 byte-accounting censuses cannot distinguish rotation-major from frame-major (relabeling file-order slots changes no byte count), so a visual render comparison against the original engine (Proton; B-073 / SA-11 family) is still pending and any retail multi-direction draw order is UNVERIFIED. Port-internal, NOT retail evidence: the port's own scene animation indexing for engine-owned/synthetic assets packs `(rot & 7) << 11 | frame` (`src/map/mapscene.c`, `src/art/objaid.c`) — a rule for assets the port itself lays out (`artsynth` writes `rotation_count = 8`).
- **Residual interpretations (UNVERIFIED):** The 423 no-`k` Static files show that zero-frame ambiguity is refuted (all have `frameCount ≥ 1`). The 262 files with 0 remaining bytes and 161 files with unconsumed trailing bytes are candidate atypical encodings or multi-blob variations, which remain **UNVERIFIED** pending byte-level inspection.
