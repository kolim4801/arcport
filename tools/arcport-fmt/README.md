# Format census (B-054)

`arcport-fmt census art|mes|pro|all <install_dir> [--all-layers]`

Runs every numbered check in ART §10 (9 lines), MES §10 (6), and PRO §9
(9). Each output line starts `check N: <format>`. Default selection is the
resolved VFS winner; `--all-layers` scans each physical copy, including shadows.
`ARCPORT_MODULE` selects the module, as for the VFS tools. The install is read only.

Counters and histogram labels describe their population. `n` is the number of
observations; min/max/mean and `key:count` entries describe that population.
`failures` counts diagnostics (a file can produce several); `errors` groups them
by the negative `ARC_FMT_*` code, plus `-8` for VFS read failure. `paths` holds
at most 20 distinct failing paths per check; unsafe path characters are hex
escaped. Input read failures count in every check for that format. Checks that
need a full header/frame table omit unavailable observations after a parse
failure; file counts and parse/outcome counters retain those failures.

ART check 1 separately counts parse failures and exact length mismatches against
header dataSize totals, and checks trailing bytes against frame blob sizes.
Check 3's histogram keys are `(Static, populated directions)`. Check 7 counts
raw/RLE/oversized frames and checks RLE controls without allocating pixels.
Check 9 emits exact distinct counts per array slot and per-file constant-array
counts; palette sample min/max/values are deliberately private.

MES physical line lengths exclude LF and a preceding CR. There is no assumed
M1 line cap: check 4 gives the observed maximum distribution, check 1 explicitly
marks the cap unknown. The parser's failures are non-M1 errors. Check 3 scans
all complete tokens on accepted lines, including extra tokens the reader ignores.
Check 5 counts high bytes (a context-free histogram), per-file counts and distinct
high-byte counts. Check 6 counts distinct indices repeated in each file.

PRO check 1 includes physical loose-copy and loose `data/proto/` counts independent
of selection; shadowed-copy count applies to the default resolved run (zero in
all-layers mode). Compare the loose count against the spec's 1358 on the Mac;
this fixture-independent tool does not treat a different install as corrupt.
Check 2 histograms the full 32-bit version. Check 4 checks the bitmap span selected
by type; there is no separately encoded length to compare. Check 5 checks the
prototype discriminator (the collection-count absence follows from that rule).
Check 6 decodes prototype bodies densely per `fmt-pro.md` §11.5 (B-094/D-102),
reading every field in bit order regardless of bitmap bits. Unknown-stop `(objectType,bit)`
pairs are candidate gaps only. Check 7
counts every set bit even when decoding stopped earlier. Check 8 counts ObjectIDs
in headers and successfully decoded ObjectID/handle-array fields; fields beyond
a stop are unavailable. Padding values remain private; exact distinct/zero counts
are printed. `oidType` histogram keys use their unsigned 16-bit representation
(65535 = -1, 65534 = -2).

All asset-derived output is aggregate counts/histograms/statistics, plus failing
VFS paths. No text, pixels, palette samples, ObjectID payloads or property values
are printed. Temp files hold histogram keys only and are anonymous/closed on
completion. Sorting uses fixed 4096-key runs and external merge passes: aggregate
RAM does not grow with corpus size or distinct-value count. The VFS index and one
file (plus its parsed representation) remain resident; disk use grows with the
number of histogram observations. Temporary storage failure is an operational
error, reported on stderr. Usage/install/index errors return nonzero; malformed
or unreadable individual assets return zero after reporting diagnostics.

Run on the user's Mac, then fold **only aggregate output** into the format specs
(B-053). A6 sprite interleave and M1/M2/M4 oracle observations remain separate;
this census cannot establish them. Never commit any generated asset fixtures,
raw game files, or temporary histogram files.

# Aggregate Probes (B-068)

`arcport-fmt census art|mes|pro|all <install_dir> [--all-layers] [--probe]`
`arcport-fmt census probe|probe-art|probe-mes|probe-pro <install_dir> [--all-layers]`

Runs aggregate-only probes designed for B-068 spike investigations across an install.
Output is strictly aggregated (counts, distributions, crosstabs) and never prints
filenames, paths, text lines, or raw field values.

- **ART**:
  - For Static files with no closing direction count `k` in `1..8` and non-static accounting mismatches:
    histograms of `frameCount`, palette-block count, and `remaining-bytes-at-best-k` (256-byte bucketed).
  - Cross-tabulation of closing-`k` vs `frameCount`.
  - Count of oversized frames and files containing oversized frames.
  - For Static files with `k > 1`: equality counts only (files with all stored directions byte-identical
    in headers and/or frame blobs).
- **MES**:
  - Histogram of physical line lengths in 256-byte buckets.
  - Counts of lines over 1024 and 2048 bytes.
  - Count of files with duplicate indices and duplicate count distribution.
  - Count of entries spanning newlines, files with multiline entries, and multiline tokens.
  - Count of unbalanced braces (total, line count, file count).
- **PRO**:
  - Distribution of records by 32-bit version.
  - Classification of records and ObjectIDs by padding pattern class (all-zero vs nonzero pad).
  - Cross-tabulation of version vs record padding class.

# ScriptArray Attachment Probes (B-089)

`arcport-fmt census probe-scrlink <install_dir>`

Runs aggregate-only probes designed for `script-vm.md` §14 checks 7 and 8 (spikes S1c and S1e) across an install.
Walks resolved PRO files, MOB files, and SEC-embedded objects via existing VFS/readers, reading each object's ScriptArray property (12-byte `GameObjectScript` elements).
Output is strictly aggregated (counts, distributions, crosstabs) and never prints filenames, paths, raw values or text.

- Objects scanned per container kind (PRO, MOB, SEC, total).
- Objects whose body decode stopped before the ScriptArray bit (bit 31).
- Objects with ScriptArray present vs absent vs malformed.
- Histogram of array length (large ranges bucketed).
- Per-attachment-point-index presence of nonzero script_id (SAP 0..35, over_35).
- Count of script_id values with no matching .scr in the resolved set (total nonzero refs checked, unresolved refs, and distinct unresolved IDs; counts only).
- Distinct-value and zero counts of counters and flags fields per element position (§14 check 8).
- Cross-tabulation of array length vs object type.

# Object Decoding Failure Probes (B-091)

`arcport-fmt census probe-objfail <install_dir>`

Runs aggregate-only diagnostic probes designed for B-091 (D-096, H-PRO-3 / MOB residual) across an install.
Walks resolved PRO files, MOB files, and SEC-embedded objects through existing VFS/readers and the shared object codec (`src/fmt/object.c`).
Output is strictly aggregated (counts, distributions, histograms, crosstabs) and never prints filenames, paths, raw values or text.

Per container kind (pro, mob, sec):
- Summary of outcomes (`ok`, `trailing`, `unknown_bit`, `truncated`, `invalid`, `bad_header`, `header_truncated`).
- Cross-tabulation of `objectType x outcome` (ok, trailing, unknown_bit, truncated, invalid, bad_header).
- For truncated/invalid (when property loop reached): histogram of `(objectType, failing bit, wire type)` where decoding failed.
- For trailing: histogram of `(objectType, last decoded bit)` and per-objectType trailing-size buckets (`1`, `2-3`, `4-7`, `8-15`, `16-31`, `32-63`, `64-127`, `128-255`, `256-511`, `512+`).
- Per objectType: histogram of set-bit count (popcount of the property bitmap).
- Per `(objectType, bit)`: how often the bit is set, split by outcome ok vs non-ok (nonzero cells only).
- `trailing_exact`: exact trailing byte count histogram `(type,trailing_bytes=count)` for exact sizes 1..511 and a 512+ bucket (B-093).
- `trailing_by_last_bit`: histogram of `(type,last_bit,trailing_bytes=count)` using the same exact 1..511 and 512+ sizes (B-093).
- `ok_vs_trailing_bitset`: for each objectType, count of distinct set-bit patterns per outcome ok/trailing plus top 8 patterns per outcome as set-bit index lists with counts (ordered by count desc then lexicographic), exact deduplication up to cap 65536 via open-addressing hash index, saturated with `distinct>=` and overflow in `other` (B-093).

# Live Map and Object Loading Census (B-096)

`arcport-fmt census mapload <install_dir>`

Validates the live map path (`arc_map_loader` + `arc_proto_registry` + `arc_map_source_vfs`, B-064/D-075/D-079) end to end over every resolved map directory in the VFS:
- Map directories enumerated via `arc_vfs_enumerate` and processed in deterministic sorted order (`open` for the first successful map, establishing the baseline; `transition` for subsequent maps). Any map whose open or transition fails skips dimensions, terrain, sector, and object accounting.
- Tallies of open outcomes per error code, map dimensions, and terrain readiness.
- Viewport walk of each map in non-overlapping viewports of at most 256 sectors (16x16 sectors = 1024x1024 tiles) via `arc_map_loader_view`, iterating in 64-bit coordinates and clamping viewport ends without signed overflow, tallying decoded, absent, and failed sectors with error codes, `decode_count`, and `miss_count`.
- For every SEC object of decoded sectors and every object of `.mob` files: objects with invalid headers (unless the parse got through header and bitmap: `obj->bitmap_valid`, `object_type < 18`, non-zero bitmap length, not bad header) are recorded in `census mapload: header_invalid` by error code without type attribution, prototype reference classification, or field resolution. Valid objects undergo 6-category prototype reference classification and per-valid-bit field resolution tallying `INLINE`, `INHERITED`, `ABSENT`, `PROTO_MISSING`, and error codes, histogrammed by object type. Prototype lookups count missing prototypes (`ARC_FMT_ENOENT`) as `missing_enoent` and non-ENOENT registry lookup errors (including `ARC_FMT_EIO` and `ARC_FMT_ENOMEM`) in a separate `census mapload: proto_ref_error` histogram by error code.
- Exit status and sector failures: a `hard_fail` flag set by any `ARC_FMT_ENOMEM` or `ARC_FMT_EIO` (read failure on an existing key or index failure) from any path (map open/transition, sector read, sec parse, proto registry get/lazy load, field resolve, mob read/parse) triggers a nonzero exit status with aggregate-only stdout and message on stderr (checked also on the `continue` path for failed opens). In the sector failure path, when `arc_map_loader_sector_sec` returns NULL but re-parse returns OK, tallies a distinct `load_fail` bucket, ensuring `sector_failures total` always equals sectors failed. Read failures and parse failures on `.mob` files are recorded in `census mapload: mob_read_fail` and `census mapload: mob_parse_fail` by error code.
- `census mapload: proto_requests`: reports `total`, `distinct`, `lookups_ok`, `lookups_failed`, `missing_enoent`, `cache_hits`, and `cache_misses` (real hit/miss counts exposed by `arc_proto_registry`).
- `census mapload: coverage`: reports resolved `.prp`, `.sec`, and `.mob` keys as visited (under maps root and consumed by a successfully opened map; `visited_prp` counts only `map.prp` files that were actually read; `.sec` counted as visited only if its stem is the canonical decimal of the key with no leading zeros unless exactly "0", the key round-trips via `arc_sector_key`, and coordinates are in-grid), unvisited in maps (`unvisited_in_maps_prp`, `unvisited_in_maps_sec`, `unvisited_in_maps_mob`: failed map open, stray file directly under maps root, missing/zero dims, non-numeric or non-canonical stem or out-of-grid coordinates or key >= 1<<58, unread or extra `.prp` not named `map.prp`), outside maps root (`outside_prp`, `outside_sec`, `outside_mob`), and total keys per extension (`total_prp`, `total_sec`, `total_mob`), maintaining `visited + unvisited_in_maps + outside == total`.
- Transition baseline violations (resident sectors and cache bytes returning to post-open baseline) and peak resident bytes.
- Strictly aggregate-only lines prefixed `census mapload:` containing zero paths, map names, proto numbers, field values, text, path separators, or file extensions.

# Script/Dialog Store Census (B-065d followup)

`arcport-fmt census scrvfs <install_dir>`

Exercises the B-065d load-by-number store path the way the engine will, over a whole install: builds the number -> resolved-VFS-path index (`arc_asset_index`), then fetches EVERY indexed `.scr`/`.dlg` BY NUMBER through `arc_scr_store`/`arc_dlg_store` and the SHARED decoded-asset LRU (`arc_cache`, SA-06 §11) — twice, so pass 0 decodes (misses) and pass 1 is served from residency (hits; a released entry stays cached until budget pressure evicts it). Output is strictly aggregate-only (counts and byte totals; no paths, names, values or text):

- `census scrvfs: index`: distinct numbers, duplicate numbers and numberless basenames per kind (scr/dlg).
- `census scrvfs: fetch`: fetch totals and outcomes per kind (ok / enoent / load_fails); a load failure is a data fact, never a tool error (exit 0).
- `census scrvfs: lru`: per-tag LRU counters (hits, misses, inserts, evicts, rejects, load_fails, resident/peak bytes, resident entries) — the shared-budget hit/miss accounting for the SCRIPT and DIALOG tags.
- `census scrvfs: tables`: parsed-table entry counts per kind (parsed, entries sum/min/max, pass 0 only, so each distinct table is counted once).

# SEC TileBits Census (B-097 / B-098)

`arcport-fmt census tilebits <install_dir>`

Validates the pure integer tile ArtID and Facade ArtID decode (`src/art/tileaid.{c,h}`, D-109, D-111) and art key resolution over every resolved `.sec` file across all roots in the VFS:
- Loads the tile name catalog (`art/tile/tilename.mes`) and facade name catalog (`art/facade/facadename.mes`) from the VFS into in-memory tables `arc_tile_table` and `arc_facade_table`.
- For every tile `u32` across all sectors:
  - Tallies type nibble histogram (`bits 28..31`), testing the distribution of type 0 (tile) and type 11 (facade).
  - For type 0: decodes with `arc_tile_aid_decode` and tallies per-field value ranges and frequency histograms (`num1`, `num2`, `raw_edge`, `raw_frame`, `tile_type`, `flippable1`, `flippable2`, `reserved_bits`, `mirrored`).
  - For type 11 (facade): decodes with `arc_facade_aid_decode` and tallies field ranges/histograms (`number_distinct`, `number_min`, `number_max`, `frame_min`, `frame_max`, `tile_type_indoor`, `tile_type_outdoor`).
  - Builds canonical art keys (`art\tile\...` and `art\facade\%s.art`) and tests existence in the VFS.
  - Reports aggregate key outcomes over distinct decoded keys/words and over all tiles.
  - For type 0 missing keys, reports breakdown by table range (`num1_oor`, `num2_oor`, `both_oor`, `art_missing`), reason class (`transition`, `solid`, `indoor`, `mirrored`, `not_mirrored`), and edge histogram.
  - Tests explicit fallbacks for missing transition art (alternate edge table, inverse pair, primary base tile, secondary base tile) and reports how many resolve.
  - For every distinct existing tile art and facade art file, tests opening and header parse with the ART reader (`arc_art_open`), reporting `art_parse_ok` and `art_parse_fail`, frame count distribution of resolved tile arts, and facade art frame bounds vs facade word frame bounds (`frame_ok` vs `frame_oob`).
  - Outputs a final summary line `census tilebits: resolved_all_tiles total=N ok=N missing=N` across both types.
- Strictly aggregate-only lines prefixed `census tilebits:`, containing zero file paths, tile names, raw `u32` values, text, or path separators:
  - `census tilebits: sec_status sec_read_fail=N sec_parse_fail=N sectors_without_tiles=N`: sector scan status line; command exits nonzero if read_fail or parse_fail > 0.
  - `census tilebits: invalid_nibble nibble=N count=N bits: b0=N ... b27=N`: emitted per unrecognised nonzero nibble value (nibble != 0 && nibble != 11).
  - `census tilebits: art_parse distinct_existing=N art_parse_ok=N art_parse_fail=N`.
  - `census tilebits: tile_art_frames (frames=count): ...`: frame count distribution of resolved tile arts.
  - `census tilebits: facade_table size=N`: entries loaded from `art/facade/facadename.mes`.
  - `census tilebits: facade_fields number_distinct=N number_min=N number_max=N frame_min=N frame_max=N tile_type_indoor=N tile_type_outdoor=N`.
  - `census tilebits: facade_field_hist tile_type (val=count): (0=N) (1=N)`.
  - `census tilebits: facade_words_distinct total=N ok=N missing=N`.
  - `census tilebits: facade_keys_distinct total=N key_ok=N key_missing=N`.
  - `census tilebits: facade_keys_all_tiles total=N key_ok=N key_missing=N`.
  - `census tilebits: facade_art_parse distinct_existing=N art_parse_ok=N art_parse_fail=N`.
  - `census tilebits: facade_art_frames frame_count_min=N frame_count_max=N frame_ok=N frame_oob=N`: frame count bounds of existing facade arts, and distinct facade words with frame within art frame bounds vs >= (out-of-bounds).
  - `census tilebits: type0_missing_classes transition=N solid=N indoor=N mirrored=N not_mirrored=N`.
  - `census tilebits: type0_missing_edges (edge=count): ...`.
  - `census tilebits: type0_fallback_resolved distinct_alternate=N distinct_inverse=N distinct_base=N distinct_total=N tiles_alternate=N tiles_inverse=N tiles_base=N tiles_total=N`.
  - `census tilebits: distinct_paths primary=N fallback=N`: distinct primary paths and distinct resolved fallback paths (case-insensitive path sets).
  - `census tilebits: resolved_all_tiles total=N ok=N missing=N`.

# Object Art Census (B-100)

`arcport-fmt census objart <install_dir>`

Validates the object ArtID decode and resolution rules (`src/art/objaid.{c,h}`, D-115) across all SEC and MOB objects in the VFS:
- Loads all 16 object message tables and tilename catalog into in-memory `arc_objaid_tables`.
- For every object across all SEC sectors and MOB files:
  - Resolves common fields (`CurrentAid` with fallback to `Aid`, `Location`, `OffsetX`, `OffsetY`, `BlitFlags`, `ObjectFlags`, `SceneryFlags`) via prototype inheritance (`src/map/objfield.{c,h}`).
  - Tracks skip flags (`destroyed`, `off`, `dont_draw`, `invisible`, `inventory`).
  - Decodes ArtID type nibble (1..14) and evaluates candidate resolution (`arc_objaid_resolve`).
  - Probes file existence in VFS, verifies ART header parse, and validates frame/rotation bounds.
- Strictly aggregate-only lines prefixed `census objart:`, containing zero file paths, map names, or raw `u32` values:
  - `census objart: total_objects=N drawn_objects=N skipped_total=N`
  - `census objart: skipped_flags destroyed=N off=N dont_draw=N invisible=N inventory=N`
  - `census objart: skipped_objects skipped_null_aid=N skipped_no_location=N field_errors=N`
  - `census objart: object_types (type=count): ...`
  - `census objart: invalid_unknown_types=N`
  - `census objart: invalid_art_type=N`
  - `census objart: nibble N: count=N key_ok=N key_missing=N table_missing=N file_exists=N parse_ok=N frame_oob=N rotation_oob=N static_rotation_collapsed=N invalid_art_type=N`
  - `census objart: distinct_keys total=N missing=N`
  - `census objart: parse_failures distinct_parse_fail_files=N (code=count): ...`
- Nonzero exit on any sector/mob read or parse failure. Field resolution errors (`field_errors`) from corrupted or unreadable prototypes are recorded and the object skipped.

# Headless Map Render (B-099 / B-100)

`arcport-fmt render <install_dir> --map-index N [--center tx,ty] [--size WxH] [--objects] [--out file.png]`
`arcport-fmt census render <install_dir> [--objects]`

Renders a map's ground layer (true tiles and facades) and optionally the object/sprite layer (`--objects`) headless to an internal ARGB surface, using real art resolution (`src/art/tileres.{c,h}`, `src/art/objaid.{c,h}`) and ArcNET isometric projection geometry (80x40 pixel tiles, screen projection `sx = ox + (ry - rx) * 40`, `sy = oy + (rx + ry) * 20`, anchor `sx - 39`, diagonal draw order, horizontal mirroring for type-0 mirrored tiles).

- `render`:
  - `--map-index`: zero-based position in the deterministic sorted map list (same order as `census mapload`). Never prints map names or paths.
  - `--center`: center tile coordinates `tx,ty`. Defaults to map center `(width/2, height/2)`.
  - `--size`: frame dimensions in pixels `WxH`. Defaults to `960x600`.
  - `--objects`: enable object sprite pass over the ground layer (3-band draw order sorting, Wall/Portal hotspot adjustments, screen-bounds culling). Without this flag, output and checksums are 100% ground-only.
  - `--out`: optional output PNG path (encoded via stored DEFLATE blocks).
  - Output is strictly one aggregate line:
    `render: map_index=%zu dims=%dx%d tiles_queried=%llu tiles_culled=%llu tile_sprites_drawn=%llu fallback_draws=%llu distinct_arts=%llu distinct_overflow=%llu nonblack_fraction=%.6f checksum=0x%016llx`
    (When `--objects` is specified, extra counters are appended: `objects_drawn=%llu objects_culled=%llu objects_skipped=%llu object_fallbacks=%llu object_fallbacks_parse=%llu objects_overflow=%llu objects_field_error=%llu`).
  - `objects_skipped` (and `skipped_null_aid`) count only objects strictly inside the camera tile window; objects in the 16-tile margin are collected for drawing tall sprites without inflating skip counts. Embedded rotation is passed from resolver to scene as a single source of truth.
  - Exit code is 0 on success, nonzero on error.

- `census render`:
  - Iterates every map in the deterministic sorted map list, opens each map at its center with a fixed `960x600` viewport, renders one frame headless, and prints the aggregate `census render:` line for each map index.
  - Supports optional `--objects` flag to render sprites across all maps.
  - Per-map line appends `objects_overflow=%llu objects_field_error=%llu` when `--objects` is specified.
  - Emits summary totals line:
    `census render totals: maps_rendered=%zu sum_tiles_culled=%llu sum_fallback_draws=%llu sum_distinct_overflow=%llu maps_with_fallbacks=%zu maps_blank=%zu min_nonblack=%.6f max_nonblack=%.6f`
    (When `--objects` is specified, object sums are appended: `sum_objects_drawn=%llu sum_objects_culled=%llu sum_objects_skipped=%llu sum_object_fallbacks=%llu sum_object_fallbacks_parse=%llu sum_objects_overflow=%llu sum_objects_field_error=%llu`).
  - Note: `fallback_draws` and `sum_fallback_draws` include object fallbacks in addition to ground tile fallbacks.
  - Nonzero exit on any map open, load, or render failure.





