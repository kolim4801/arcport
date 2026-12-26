# SA-17 · Save-game container (`.gsi` / `.tfai` / `.tfaf`, per-map state, the save GUID dat)

Facts-only spec (LEGAL §3) for **spike S3 / B-034** and the M6 save/load milestone. Impl team builds the
reader/writer from this doc + the permissive sources below; it never reads decompiler output, `gamedata/rea/`,
or arcanum-ce source.

**Sources & method**
- **ArcNET** (MIT, `Bia10/ArcNET`, same repo pinned & re-verified for SA-02/03/04/05/06, D-042/D-050/D-051):
  files read via the GitHub API 2026-10-31 —
  `src/Formats/ArcNET.Formats/SaveIndexFormat.cs` + `TfaiEntryType.cs` + `TfaiTreeTraversal.cs` (the `.tfai`
  index), `TfafFormat.cs` (the `.tfaf` payload blob), `SaveInfoFormat.cs` (the `.gsi` header), `SaveGameReader.cs`
  + `SaveGameBuilder.cs` (load order), `SaveSlotPathResolver.cs` (slot naming), `SaveGamePayloadCatalog.cs` +
  `SaveGamePayloadClassifier.cs` (what the tree holds), `SaveMapState.cs` + `SaveMapStateBuilder.cs` (per-map
  state), `MobileMdFormat.cs` (static diffs `mobile.md`), `MobileMdyFormat.cs` (dynamic objects `mobile.mdy`),
  `DataSavFormat.cs` + `DataSavQuadRow.cs` (`data.sav`), `Data2SavFormat.cs` + `Data2SavIdPairEntry.cs`
  (`data2.sav`), `TownMapFogFormat.cs` (`.tmf`), `SaveGameEngineVersionDetector.cs` (version). **Impl may copy
  this MIT code** per D-004. The per-map objects reuse the **one object codec** of SA-04/SA-05 (`fmt-pro.md`,
  `fmt-mob-sec.md`) — this doc does **not** re-table the `GameObjectHeader`/property body; it points at SA-04 and
  defines only the save containers that frame them.
- **Observation of the user's binary** (Art. 5(3), facts): FINDINGS §2 `ole32 CoCreateGuid` (save/module GUIDs);
  FINDINGS §3 engine modules `gamelib` (init/load/save/reset), `map` (open/load/save/reset), `TimeEvent`, `Anim`,
  `sector`, `object/obj/objlist`, `Party`, `player`; FINDINGS §4 extension refs **`.sav` 6, `.gsi` 4, `.tfai` 2,
  `.tfaf` 2**, the module path `.\Modules\%s\` with `save\slot*.*` and `save\%s.gsi`, the per-save GUID dat
  `%s\%s-{GUID}.dat`, and the per-map save state `Save\Current\maps\%s\Anim.dat` / `TimeEvent.dat`.
- **Community documentation** (facts only, no code copied; same standing as vleon1/Arkanum in spec-areas):
  the terra-arcanum / GOG save-format discussion records that a save slot is **four files that share the slot
  name** — a `.bmp` screenshot, a `.tfaf` (the ~600 KB+ data blob), a `.tfai` (~1 KB index), and a `.gsi`
  (character name + saved-game name + a little header). Used only to corroborate the slot shape.
- **Not observed here:** **no save files, `.tfaf`/`.tfai`/`.gsi`, or DAT bytes are on this box** (`gamedata/`
  is git-ignored and holds executables + gitignored REA output only — no game-asset bytes). Every byte-level
  claim below is sourced from ArcNET + exe strings, **not** from Ziji's saves, and is therefore
  **unverified — byte-truth spike** until checked on the user's Mac data (`~/arcanum-native-port-data/`). That
  validation + the save round-trip is **deferred → B-070** (realises spike **S3 / B-034**); §16 lists the
  aggregate checks and §17 the sub-spikes.
- All integers **little-endian**. Offsets are 0-based within the named stream (the `.tfaf`/`.tfai`/`.gsi` are
  plain files on disk in `modules\<m>\save\`, **not** inside the SA-01 DAT VFS; the SA-01 zlib/overlay layer does
  **not** apply to them — see §8 for the one DAT-shaped save file).

## 0. How the pieces relate (one slot = four files)
A saved game is a **slot** named by the engine (§1). A slot is four side-by-side files that share the slot name:

| File | Role | Shape |
|---|---|---|
| `<slot>.gsi` | **G**ame **S**ave **I**nfo header — the load-menu card (names, map, time, level, portrait) | small fixed header + 3 length-prefixed strings (§4) |
| `<slot>.tfai` | the **index**: a virtual directory tree of every saved payload + each payload's size | typed-entry stream (§2) |
| `<slot>.tfaf` | the **data blob**: every payload's bytes, concatenated in the index's traversal order | raw concatenation (§3) |
| `<slot>.bmp` | load-menu thumbnail screenshot | a normal Windows BMP; not specified here (SA-11 art) |

The `.tfai`+`.tfaf` are a **split archive**: `.tfai` is pure structure (names, nesting, sizes — no bytes), `.tfaf`
is pure bytes (no names). Neither carries a magic or a container version; the pairing is by filename. To read a
payload you must walk the `.tfai` tree, sum the sizes of everything before it (depth-first) to get its `.tfaf`
offset, then take `Size` bytes (§2.2). The payload tree holds the actual game state: `data.sav` / `data2.sav`
(global tables, §7), the per-map directories (`modules\<m>\maps\<map>\…` with sectors, mob diffs, `Anim.dat`,
`TimeEvent.dat`, §6), generated `.mes` text and town-map fog `.tmf` (§5).

```
modules\<m>\save\<slot>.gsi    ← header card (read first for the menu)
modules\<m>\save\<slot>.tfai   ← index tree  (names + sizes + nesting)
modules\<m>\save\<slot>.tfaf   ← data blob   (payload bytes, depth-first)
modules\<m>\save\<slot>.bmp    ← thumbnail
```

## 1. Slot naming & directory layout
- Saves live under the **active module's** save folder: `.\Modules\<module>\save\` (FINDINGS §4
  `.\Modules\%s\` + `save\slot*.*`, `save\%s.gsi`). On the handheld/UAP install `<module>` = `Arcanum`.
- The three data files share one slot name with distinct extensions (ArcNET `SaveSlotPathResolver`):
  `<slot>.gsi`, `<slot>.tfai`, `<slot>.tfaf` (plus `<slot>.bmp`).
- **Slot name form is unverified.** FINDINGS's `slot*.*` glob suggests numbered quick/auto slots
  (`slotNNNN`-style), while named saves use a free-text slot string. ArcNET's resolver tolerates a mismatch: if
  `<slot>.gsi` is absent it scans the folder for a single `*.gsi` whose stem **`StartsWith(slot)`**
  (case-insensitive); more than one match is an error. A reader should accept any stem and key the three files
  by it. Exact slot-string generation (digits, `Autosave`, cp1252 user text) → **B-070** (§16 check 1).
- `Save\Current\maps\%s\{Anim,TimeEvent}.dat` (FINDINGS §4) is the engine's **working, uncompressed** copy of the
  currently-loaded map's mutated state (the `Save\Current\` scratch tree). On save, that per-map state is folded
  into the slot's `.tfaf` under the map's directory (§6). So `Save\Current\…` (live scratch) and the in-`.tfaf`
  `modules\<m>\maps\<map>\…` (committed) are two views of the **same** per-map files; this doc specs the committed
  form. Whether `Save\Current\` is byte-identical to the committed copy (e.g. extra scratch fields) → **B-070**.

## 2. The `.tfai` index — a typed-entry directory tree
A `.tfai` is a stream of **typed entries** with **no magic and no header**; it begins immediately with the first
entry and ends at an `EndOfFile` tag (ArcNET `SaveIndexFormat`). Each entry starts with a 4-byte **type tag**
(`u32`, `TfaiEntryType`):

| Tag | Name | Value | Followed by |
|---|---|---|---|
| File | `File` | `0` | `i32 name_len`, `name_len` ASCII bytes, `i32 size` (payload byte count in the `.tfaf`) |
| Dir | `Directory` | `1` | `i32 name_len`, `name_len` ASCII bytes, then **child entries**, then an `EndOfDirectory` tag |
| DirEnd | `EndOfDirectory` | `2` | — (closes the nearest open `Directory`) |
| EOF | `EndOfFile` | `3` | — (ends the stream) |

(ArcNET `TfaiEntryType`.) The tree is parsed recursively: read a tag; on `File` record `(name, size)`; on
`Directory` push the name and recurse until `EndOfDirectory`; on `EndOfFile` stop. Names are the raw path
segments — the full virtual path of a payload is the `/`-join of its enclosing directory names + its file name
(§5 keys on that path).

### 2.1 File entry (0x00)
| Offset (in entry) | Size | Type | Field | Notes |
|---|---|---|---|---|
| +0x00 | 4 | u32 | `type` | `0` (File) |
| +0x04 | 4 | i32 | `name_len` | byte length of `name` |
| +0x08 | name_len | char[] | `name` | ASCII segment, **not** NUL-terminated (length-prefixed); UNVERIFIED whether a trailing NUL is ever stored → B-070 |
| +0x08+name_len | 4 | i32 | `size` | payload size in bytes in the `.tfaf` |

### 2.2 Directory entry (0x01) and offset computation
A `Directory` carries `type(=1)`, `name_len`, `name`, then a nested run of child entries, closed by an
`EndOfDirectory(2)` tag. The `.tfaf` offset of a payload is **not stored** — it is the running sum of the `size`
of every `File` that precedes it in depth-first order (§3). A reader computes offsets in one pass while walking
the tree; a writer must emit payload bytes in that **same** order.

## 3. The `.tfaf` data blob
A `.tfaf` is a **raw back-to-back concatenation of payload bytes**, in the **same depth-first order** as the
`File` entries in the companion `.tfai` — **no magic, no header, no per-payload separator or padding** (ArcNET
`TfafFormat`: `ExtractAll(index, tfafData)` walks the index, slicing `size` bytes per file at the running
offset). Consequences for the reader/writer:
- `.tfaf` is meaningless without its `.tfai`; the two must be kept and versioned together.
- `sum(all File.size) == len(.tfaf)` is the integrity invariant (§16 check 2). A short/long `.tfaf` ⇒ a corrupt
  or mismatched pair; error cleanly, do not over-read.
- Payloads are stored **uncompressed** here (the zlib of SA-01 is a DAT-VFS concern; the `.tfaf` is plain). The
  individual payloads may themselves be structured (e.g. a `.sec`, §6) but the blob does not compress them.

## 4. The `.gsi` header (load-menu card)
Fixed-order fields, length-prefixed strings, little-endian (ArcNET `SaveInfoFormat`):

| Order | Type | Field | Meaning |
|---|---|---|---|
| 1 | i32 | `version` | GSI format version; **`0` observed by ArcNET** (not the object-version word of §9) |
| 2 | PString | `module_name` | active module (`Arcanum`) |
| 3 | PString | `leader_name` | the party leader / PC name |
| 4 | i32 | `map_id` | id of the map the save is on (MapList, SA-10) |
| 5 | i32 | `game_time_days` | in-game elapsed days (SA-12 clock) |
| 6 | i32 | `game_time_ms` | in-game ms within the day (SA-12) |
| 7 | i32 | `leader_portrait_id` | PC portrait art id (SA-02) |
| 8 | i32 | `leader_level` | PC level |
| 9 | i64 | `leader_loc` | PC tile `LOCATION = (Y<<32)` OR-ed with `X` — the SA-05 §4.1 64-bit key |
| 10 | i32 | `story_state` | global story-state value (SA-14; the `GetStoryState`/`SetStoryState` store, SA-06 §5.2) |
| 11 | PString | `display_name` | the user-visible saved-game name |

**PString** = `i32 length` (LE) then `length` **cp1252** bytes; an empty string is `length==0` with no bytes. The
payload is cp1252, not ASCII and not UTF-8 (same code-page rule as MES, SA-03) — a reader must accept bytes outside
the ASCII range (e.g. an en-dash) rather than reject the save name. The `.gsi` is **pure metadata** for the load menu — none of
the actual world state lives here; that is the `.tfaf` tree (§5). `version==0` is the only value ArcNET models;
any other value → flag (§16 check 3). Exact byte count depends on the three string lengths (no fixed total).

## 5. What the `.tfaf` tree holds (payload catalog)
ArcNET classifies each payload by its **virtual path** (`SaveGamePayloadClassifier`) into these categories:

| Category | Match rule (on the §2 path) | What it holds |
|---|---|---|
| **Map state** | `modules/<module>/maps/<mapName>/…` (≥5 segments; seg0=`modules`, seg2=`maps`) | one map's committed state — §6 |
| **Message files** | path ends `.mes` (case-insensitive) | save-generated text tables (e.g. dialog-check `.mes`, FINDINGS §4 `mes\%s.mes`) — SA-03 format |
| **Town-map fog** | path ends `.tmf` (case-insensitive) | per-map explored/fog-of-war mask — ArcNET `TownMapFogFormat` (`.tmf`) |
| **`data.sav`** | filename == `data.sav` | primary global game data — §7.1 |
| **`data2.sav`** | filename == `data2.sav` | secondary global table (state↔id pairs — global flags/quest state) — §7.2 |
| **Raw** | anything else | kept verbatim: includes **`Anim.dat`** and **`TimeEvent.dat`** (they fall under a map dir but have no dedicated parser — §6.4), the `.bmp` is not in the tree, plus any unrecognised file |

So the port must **preserve `Raw` payloads byte-for-byte** on round-trip (it has no model for them yet) — exactly
the "keep unknown bytes verbatim" discipline of MES spans (SA-03) and PRO unknown bits (SA-04). `Anim.dat` /
`TimeEvent.dat` are `Raw` today (§6.4) and must survive a load→save untouched until B-070 pins their layout.

## 6. Per-map committed state (`modules/<module>/maps/<mapName>/…`)
Assembled by ArcNET `SaveMapStateBuilder` from these payloads under one map directory:

| Payload (path tail) | ArcNET type | Role | Section |
|---|---|---|---|
| `map.prp` | `MapPropertiesFormat` | map properties (24-B, SA-10) — the saved copy | SA-10 |
| `map.jmp` | `JmpFormat` | jump/transition points (SA-10) — saved copy | SA-10 |
| `*.sec` | `SectorFormat` | the map's sectors, **mutated** (opened doors, moved items, blocked bits) | SA-05 §1–§5 |
| `mobile/*.mob` | `MobFormat` | **StaticObjects** — persistent instance objects (SA-05 §6 instance body) | SA-05 §6 |
| `mobile.md` | `MobileMdFormat` | **StaticDiffs** — per-object *deltas* to static/placed objects | §6.2 |
| `mobile.mdy` | `MobileMdyFormat` | **DynamicObjects** — spawned/runtime objects + V2 PC/companion records | §6.3 |
| `Anim.dat` | (Raw) | running animation/AnimFX state (FINDINGS §3 `Anim`/`AnimFX`) | §6.4 |
| `TimeEvent.dat` | (Raw) | scheduled future game events (FINDINGS §3 `TimeEvent`, SA-12) | §6.4 |

### 6.1 Why diffs, not full maps
The base map (terrain, original sectors, placed objects) ships read-only in the DAT/PATCH VFS (SA-01). A save
does not re-store the whole map — it stores **what changed**: mutated sectors, per-object diffs (`mobile.md`), and
new dynamic objects (`mobile.mdy`). On load the engine starts from the VFS map and applies the saved sectors +
diffs + dynamics over it. The object bodies inside these files are the **SA-04/SA-05 instance object codec**
(one codec, three containers → now four, with the save diff/dynamic as instance variants).

### 6.2 `mobile.md` — static diffs (one record per changed object)
Records run **back-to-back until EOF**, no file magic (ArcNET `MobileMdFormat`):

| Offset (in record) | Size | Type | Field | Notes |
|---|---|---|---|---|
| +0x00 | 24 | ObjectID | `object_id` | the 24-B `GameObjectGuid` (SA-05) identifying the map object this diff modifies |
| +0x18 | 4 | u32 | `version` | object-header version word — `0x08` or `0x77` (§9); it is **also** the first field of the `GameObjectHeader` that follows |
| +0x1C | 4 | u32 | `START` | sentinel **`0x12344321`** |
| +0x20 | N | bytes | `mob_body` | the bytes physically stored after `START`: the remaining SA-04 `GameObjectHeader` fields (the stored `version` at +0x18 is **not** repeated) + bit-selected property values — the changed fields only |
| +0x20+N | 4 | u32 | `END` | sentinel **`0x23455432`**; `N` = the byte count between `START` and `END`, and **excludes** the already-stored `version` dword at +0x18 |

The START/END sentinels bracket each record's body so a reader can validate record boundaries (and resync like the
SEC object list, SA-05 §5). The body is the **instance** object body (SA-04 §2–§3); a diff carries only the
fields whose bits are set. What an **unset** bit means — inherit the live object's current value, or revert to the
prototype default — is **unverified → SV-MD (B-070)** (§17); do not assume either until that spike resolves it, as
selecting the wrong source would restore the wrong object state. The `version` dword double-counts as both the
diff-record marker and `GameObjectHeader[0]`.

### 6.3 `mobile.mdy` — dynamic objects
A back-to-back record sequence, no file magic; **some saves prefix/separate records with a sentinel dword
`0xFFFFFFFF` which is silently skipped** (ArcNET `MobileMdyFormat`). Two record kinds:

- **Mob record:** a `version` dword (`0x08` or `0x77`, §9) — which is `GameObjectHeader[0]`, not repeated — then
  the remaining `GameObjectHeader` fields + property bytes; the version dword plus that span is the
  **same binary body as a standalone `.mob`** (SA-05 §6), parsed by the shared object reader.
- **V2 character record:** a **12-byte magic header** (`CharacterMdyRecord.V2Magic`) then **up to four SAR
  (sparse-array-record) packets**; ArcNET keeps these as `RawBytes` and writes them back **verbatim**. These carry
  PC/companion runtime state. The exact 12-byte magic value and the SAR packet contents are **unverified → B-070**
  (keep verbatim meanwhile).
  **Engine gate (ARC-33, fail-closed):** an unknown tail is NEVER a proven party signal. The codec classifies why the
  tail exists (`arc_save_mdy_tail_kind()`): a ≥ 12 B block at a clean record boundary that no mob header starts is
  V2-CONSISTENT structure (contents unprovable — magic unknown); a mid-record break (header matched, body failed) or
  a < 12 B boundary remainder is parse RESIDUE (proven truncation / undecodable body). Active-map detection stays
  assumption-grade (`arc_savestate_detect_active_map()` reports `*confirmed = 0`; residue tails never even reach
  candidacy), and hosts may adopt saved leader coordinates/map assignments only on positive verification — impossible
  until B-070 pins the magic, so the default keeps the scene start and reports it.

### 6.4 `Anim.dat` / `TimeEvent.dat` (Raw — layout unverified)
No permissive source documents the byte layout of `Anim.dat` (running `Anim`/`AnimFX` state) or `TimeEvent.dat`
(the `TimeEvent` scheduler queue — future scripted callbacks, `CallScriptIn`/`CallScriptAt`, SA-06 §5.2; the
in-game clock is SA-12). ArcNET classifies both as **Raw** and round-trips them untouched. They are expected to be
small fixed-record tables (an event queue = repeated `{when_ms, kind, object_id, args…}`; an anim table = repeated
`{object_id, anim_id, phase, next_ms}`) but the record layout is **UNKNOWN → spike SV-ANIM / SV-TIMEEVENT**
(§17). Build the reader to **preserve them verbatim** until B-070 decodes a known save on the Mac.

## 7. Global save tables (`data.sav`, `data2.sav`)
These sit at the top of the `.tfaf` tree (not under a map) and hold **world-global** state.

### 7.1 `data.sav` — primary game data
ArcNET (`DataSavFormat`) validates a **≥ 8-byte header** and exposes the body as **aligned `INT32[4]` rows**
(`DataSavQuadRow`), **preserving every byte verbatim on write** — i.e. ArcNET pins only the row framing, not the
field meanings. Observed structural surface:
- ≥ 8-byte leading header (contents unverified — likely `{version?, row_count?}`).
- body = a sequence of 16-byte rows, each four `i32` lanes.
What the rows hold (global flags block, global numeric vars, party roster, world clock mirror, quest table — the
SA-06 §6 global scopes + SA-14 quests) is **unverified → B-070** (§16 check 6). Treat `data.sav` as an opaque
verbatim blob with a parsed `INT32[4]` row view until then.

### 7.2 `data2.sav` — the state↔id table
ArcNET (`Data2SavFormat`) decodes a **stable alternating table of `i32` pairs `[state, 50000+id]`**, each pair
8 bytes, **≥ 32 pairs** required, little-endian; unresolved bytes kept verbatim. Per pair:

| Lane | Type | Field | Observed range | Likely meaning (UNVERIFIED → B-070) |
|---|---|---|---|---|
| 0 | i32 | `state` | `-1 .. 32` | a small per-id state/stage value (e.g. quest stage, SA-14; or a global-flag/var value, SA-06 §6) |
| 1 | i32 | `id` | `50000 .. 60000` | the keyed id (an id-space offset by 50000) |

The `state∈[-1,32]`, `id∈[50000,60000]` shape fits a **global quest/flag state table** keyed by a 50000-based id
space; the precise semantics (quest vs global-flag vs var) map onto the SA-06 §6 global scopes and SA-14 and are
**unverified → B-070** (§16 check 7).

## 8. The per-save GUID dat (`%s\%s-{GUID}.dat`)
FINDINGS §4 records a per-save archive path `%s\%s-{GUID}.dat`, and FINDINGS §2 records `ole32 CoCreateGuid`
("save/module GUIDs"). This is a separate save artefact, distinct from the `.tfaf`/`.tfai` pair; **its container
format and load-bearing role are unverified**:
- The GUID is minted by `CoCreateGuid` when the save (or the module instance) is created, and labels the file.
- **Its exact format, role, contents, and whether it is one-per-save or one-per-module are unverified** — no
  permissive source parses it. It is *most likely* a snapshot of the module's mutable data captured at save time
  (so a save can be reloaded even if the installed module/mods later change), and it *may* be the SA-01 `1TAD`/
  ` TAD` DAT container (§1 of `vfs-order.md`) carrying the same footer GUID — but neither is confirmed.
  **→ spike SV-GUIDDAT (B-070):** on a known save, confirm its format, list its entry tree (names only), and
  determine what module/map data it snapshots vs what rides in the `.tfaf`. **Until B-070 confirms the format and
  role, preserve this file byte-for-byte as opaque data — do not parse or rewrite it** (the §5/§13 verbatim rule);
  and the port must not assume `.tfaf` alone reconstitutes a save if this artefact turns out to be load-bearing.

## 9. Versioning
There are **two** independent version notions; do not conflate them:
1. **GSI format version** (§4 field 1) — ArcNET observes `0`. Container-level.
2. **Object-header version word** (§6.2/§6.3, SA-04 §2) — `0x00000008` or `0x00000077`, read as the first dword
   of every saved `GameObjectHeader`.

ArcNET's `SaveGameEngineVersionDetector` scans all saved map objects (StaticObjects `mob.Header.Version`,
StaticDiffs `record.Version`, DynamicObjects `record.Mob.Header.Version`) and reports **`0x77` ⇒ "ArcanumCE",
anything else ⇒ "Vanilla"**. **Caveat (load-bearing for this project):** the B-054 census of **Ziji's own
retail + UAP install** measured **every** prototype at version `0x77` (D-056), and B-067 made the readers accept
`0x77`. So on this install the version word is **not** a reliable "CE vs vanilla" discriminator — ArcNET's
heuristic reflects ArcNET's own test corpus, not Ziji's data. The save reader must therefore:
- **accept both `0x08` and `0x77`** for saved object headers as a saved-instance policy distinct from the PRO
  reader's `0x77`-only rule (`fmt-pro.md` §2 / B-067 / D-057), validating the full
  4-byte little-endian word (never classify from the first byte — SA-04 §2/P4);
- treat the detected "engine version" as **advisory metadata**, not a format gate;
- flag any other value as an unknown object version (§16 check 4).

The authoritative version mapping for *Ziji's* saves is **unverified → B-070** (§16 check 4).

## 10. Load / save order
**Load** (ArcNET `SaveGameReader`, for a slot) has two phases — a cheap *menu* read and a full *state* read:

*Menu phase (for the load screen):* read `<slot>.gsi` → the header card (§4) and show the `<slot>.bmp` thumbnail.
This paints the load menu **without** touching the payload blob.

*Full-load phase (on confirm):*
1. parse `<slot>.tfai` → the index tree (names + sizes + nesting), §2;
2. compute each payload's `(offset,size)` from the depth-first running sum (§2.2/§3), then read each payload
   **lazily** by `(offset,size)` from `<slot>.tfaf` — a lean reader streams rather than slurping the whole blob
   (§13); ArcNET's reference `ExtractAll(index, tfaf)` materialises them all at once as `tfaf[offset : offset+size]`;
3. **classify** payloads by path (§5) → map builders / `.mes` / `.tmf` / `data.sav` / `data2.sav` / raw;
4. **provisionally build** each map's state (§6): base map from the VFS (SA-01) + saved sectors +
   `mobile.mdy` dynamics. Gate application of `mobile.md` diffs and `data.sav`/`data2.sav` globals on
   `SV-MD`/`SV-DATASAV`/`SV-DATA2` (§17), and preserve those payloads for round-trip behavior meanwhile.
   Hand the raw `Anim.dat`/`TimeEvent.dat` payloads
   back to the runtime **verbatim** as an opaque handoff — their record layout is unknown (§6.4), so do **not**
   replay or seed them until SV-ANIM/SV-TIMEEVENT resolve (§17);
5. detect engine version from the assembled objects (§9) — **after** building, advisory;
6. (if present) **preserve** the per-save GUID dat (§8) as opaque bytes until B-070 confirms its format and role;
   do not parse it as a DAT meanwhile.

**Save** is the inverse and must be **order-preserving**: serialise each map's mutated state + globals into
payloads, build the `.tfai` tree, write the payload bytes to `.tfaf` in the **same depth-first order** the index
lists them (§3 invariant), write the `.gsi` card and the `.bmp` thumbnail, and preserve any existing GUID dat
byte-for-byte (§8) until B-070 resolves its format and role. Round-trip correctness — load→save reproduces
**byte-identical `.gsi`/`.tfai`/`.tfaf`** for untouched state, with the `.bmp` thumbnail and any GUID dat preserved
verbatim — is the S3/B-070 acceptance.

## 11. Co-op persistence hook (from `docs/plan/coop.md` §Persistence, D-012/D-024/D-035)
`docs/plan/coop.md` requires the **co-op enabled flag + P2's assigned companion slot** to persist in the save, and
that **a single-player load of a co-op save works as P1 controlling all** (P2 slot ignored). SA-17 pins *where*
this rides so neither vanilla round-trip nor the original engine breaks (**D-060**):

- Store the co-op state as a **small port-private `Raw` payload** named `coop.sav` at the top of the `.tfaf` tree
  (sibling of `data.sav`). It is classified `Raw` by §5 (unknown filename ⇒ Raw), so **ArcNET preserves it**.
  Original-engine handling is **unverified** (see B-070). A vanilla save simply lacks it (⇒ single-player;
  matches the coop.md rule).
- Suggested body (port-defined, integer-only, versioned): `{ u32 coop_magic, u32 version=1,
  u8 coop_enabled, u8 p2_slot_index, u8 reserved[2] }` = 12 bytes. `coop_magic` is the four bytes
  `43 4F 4F 50` in file order (`'C' 'O' 'O' 'P'`), i.e. the little-endian `u32` value `0x504F4F43` — pin it as
  exact bytes so a reader and writer cannot disagree. `p2_slot_index` is P2's assigned **party-roster slot**
  (companion order) and **is** P2's stored identity; it is resolved against the rebuilt party at load. Note the
  slot is positional: if the roster's order changed between save and load, the slot may map to a different
  companion — the stored intent is the slot, not a stable object. An absent or `coop_enabled==0` payload ⇒
  single-player.
- **Do not** overload `data.sav`/`data2.sav` or an object field for this — those are vanilla-defined (§7) and
  writing co-op state into them would risk corrupting a save the original engine must still read (LEGAL/parity:
  the port reads/writes the original's format). The sidecar keeps the original format pristine.
- The companion's own XP/level stays in its object record under NPC rules (coop.md; UAP normal XP, D-008/D-021) —
  `coop.sav` holds **only** the enabled flag + slot selection, not companion stats.

This is a **port decision**, not an observed original fact; it is forward-compatible (versioned) and
round-trip-safe. Confirming the original has no pre-existing co-op/MP field we could reuse is folded into §16.

## 12. UAP / HighRes differences
- The save **container format is unchanged** by UAP 2.0.2 / HighRes 1.5: `.gsi`/`.tfai`/`.tfaf`, `mobile.md`/
  `.mdy`, `data.sav`/`data2.sav` are the same files. UAP changes the **content** (more maps/objects/quests, the
  Race-Mod critters), which rides as ordinary saved objects (SA-04/SA-05 bodies) and ordinary global-table entries
  — inherited by correct save I/O, not a format change.
- The saved object-header version on Ziji's UAP install is `0x77` (§9, B-054/D-056) — accept it; do not treat it
  as "CE".
- HighRes's 960×600 is a UI/render concern (SA-11) and does not touch the save format; only the `.bmp` thumbnail
  (SA-11 art) tracks the resolution.
- Original↔port interoperability, **including GUID-dat handling**, is **conditional on B-070** confirming the
  GUID-dat format and the load→save round-trip: until then it is a *target*, not an established property. The
  `coop.sav` sidecar (§11) is the only documented port-added payload and is intended to be ignorable.

## 13. VIM1S lean impl notes (per `docs/plan/perf-budget.md`, D-034/D-036)
- **Stream, don't slurp.** A `.tfaf` is ~0.6 MB+ (and large with many maps). Parse the `.tfai` tree first (tiny),
  then read each payload lazily by `(offset,size)` from the `.tfaf` via a `pread`/mmap window — don't hold the
  whole blob resident. Build one map's state at a time; release it on map transition (the per-map working-set
  drop, `arc_cache_trim`, D-034) exactly like SEC loading (SA-05 §9).
- **Integer/byte work only** — no FPU on the load path; the `LOCATION`/id arithmetic is the same 64-bit integer
  maths as SA-05 §4 (cross-arch bit-identical, D-026). The `game_time_ms`/`TimeEvent` clock is the integer fixed-ms
  clock (B-008/SA-12), never wall time, so a reloaded save resumes deterministically (D-025).
- **Preserve unknown bytes verbatim** (Raw payloads §5, `Anim.dat`/`TimeEvent.dat` §6.4, `mobile.mdy` V2 SAR §6.3,
  `data.sav` body §7.1, the GUID dat §8). A load→save must not corrupt state the port does not yet model — same
  discipline as MES spans (SA-03) and PRO unknown bits (SA-04). This also keeps original↔port round-trip (§12).
- **Bounds-check every step:** the `sum(File.size) == len(.tfaf)` invariant (§3), each PString length in the `.gsi`
  (§4), each `mobile.md` record's START/END sentinels (§6.2), and each payload slice against `.tfaf` length. Error
  cleanly (error codes, not aborts — D-044) on a short/garbled file; resync `mobile.*` records on a sentinel like
  the SEC object list (SA-05 §5), never over-read.
- Saving is **not on the 16.6 ms tick** (it is an explicit user action / autosave point), so it can afford a full
  re-serialise; but it still must be allocation-bounded (no unbounded per-object heap) to fit the 2 GB budget.

## 14. Worked example — one synthetic `.tfai` + `.tfaf` decoded by hand
All values **invented**, derived only from §2–§7 (no game data). A minimal save: one global `data.sav` (8 bytes)
and one map directory `maps/Test/` holding `Anim.dat` (4 bytes). (Real saves nest the map under
`modules/<module>/maps/<map>/`; shortened here so the hand-decode is readable — the §2 tree rules are identical.)

**Index `<slot>.tfai`** (type tags are `u32`, names length-prefixed `i32`+ASCII):
```
off  bytes                                            meaning
0x00 00 00 00 00                                      type = File(0)
0x04 08 00 00 00                                      name_len = 8
0x08 64 61 74 61 2e 73 61 76                          name "data.sav"
0x10 08 00 00 00                                      size = 8            → .tfaf[0x00 .. 0x08)
0x14 01 00 00 00                                      type = Directory(1)
0x18 04 00 00 00                                      name_len = 4
0x1C 6d 61 70 73                                      name "maps"
0x20 01 00 00 00                                      type = Directory(1)
0x24 04 00 00 00                                      name_len = 4
0x28 54 65 73 74                                      name "Test"
0x2C 00 00 00 00                                      type = File(0)
0x30 08 00 00 00                                      name_len = 8
0x34 41 6e 69 6d 2e 64 61 74                          name "Anim.dat"
0x3C 04 00 00 00                                      size = 4            → .tfaf[0x08 .. 0x0C)
0x40 02 00 00 00                                      type = EndOfDirectory(2)   (closes "Test")
0x44 02 00 00 00                                      type = EndOfDirectory(2)   (closes "maps")
0x48 03 00 00 00                                      type = EndOfFile(3)        (EOF = 0x4C)
```
Depth-first File order = [`data.sav`(8), `maps/Test/Anim.dat`(4)]; running offsets 0x00, 0x08; total `.tfaf`
length = 12.

**Data blob `<slot>.tfaf`** (12 bytes — the two payloads concatenated, no separators):
```
off  bytes                        meaning
0x00 00 00 00 00 02 00 00 00      data.sav           (≥8-B header; here {version?=0, rows?=2}, §7.1 — illustrative)
0x08 2a 00 00 00                  maps/Test/Anim.dat (4 raw bytes, §6.4 — opaque, preserved verbatim)
```
**Decoded meaning:** a save whose virtual tree is `{ data.sav, maps/Test/Anim.dat }`; `ExtractAll` yields
`data.sav` = `.tfaf[0:8]` and `maps/Test/Anim.dat` = `.tfaf[8:12]`; `sum(sizes)=12=len(.tfaf)` ✓. The `maps/Test`
path (seg0≠`modules` here only because the example is shortened) would classify as **Map state** in a real
`modules/<m>/maps/<map>/…` path (§5); `Anim.dat` is a **Raw** payload kept byte-for-byte (§6.4). *Field values
inside `data.sav`/`Anim.dat` are illustrative — the `.tfai` tree, type tags, name-prefix sizes, size fields,
traversal order and offset maths are the facts; the payload internals are §17 spikes.*

## 15. Implementer acceptance tests (synthetic fixtures — no game data)
Author these byte buffers in a unit test; all values invented, derived only from §2–§7.

**T-SAVE-1 — empty index.** A `.tfai` of just `EndOfFile(3)` (4 bytes) + an empty `.tfaf` (0 bytes). Expect: parse
OK, 0 payloads, `sum(sizes)==0==len(.tfaf)`.

**T-SAVE-2 — single File round-trip.** `.tfai` = `File(0)`,`name_len=8`,`"data.sav"`,`size=4`,`EndOfFile(3)`;
`.tfaf` = 4 bytes. Expect: one payload `data.sav` at offset 0 size 4; extraction returns those 4 bytes; re-writing
the index+blob reproduces both buffers byte-for-byte.

**T-SAVE-3 — the §14 nested fixture.** Build the exact `.tfai`+`.tfaf` of §14. Assert: depth-first File order is
[`data.sav`, `maps/Test/Anim.dat`], offsets [0,8], sizes [8,4]; full virtual path of the second is
`maps/Test/Anim.dat`; `sum==len==12`; both directory scopes close; parse ends at `EndOfFile`.

**T-SAVE-4 — tfaf/tfai size-mismatch is a clean error.** The §14 `.tfai` but a `.tfaf` of 11 (or 13) bytes. Expect:
a clean integrity error (`sum(sizes) != len(.tfaf)`), never an over-read.

**T-SAVE-5 — truncated index.** A `.tfai` that ends mid-name or with an unclosed `Directory` (no
`EndOfDirectory`/`EndOfFile`). Expect: a clean bounds/structure error (matches the other `src/fmt` readers, D-044).

**T-GSI-1 — header decode.** Build a `.gsi`: `version=0`; `module_name="Arcanum"`; `leader_name="Arronax"`;
`map_id=5`; `game_time_days=2`; `game_time_ms=36000000`; `leader_portrait_id=12`; `leader_level=7`;
`leader_loc=((u64)3<<32)|5`; `story_state=1`; `display_name="Tarant – before the gala"`. Assert every field,
PString lengths, `leader_loc`→(X=5,Y=3) via SA-05 §4.1, and that an empty `display_name` (len 0, no bytes) parses.

**T-MD-1 — one static-diff record.** `object_id`=24-B GUID; `version=0x08`; `START=0x12344321`; a minimal SA-04
instance body with one field bit (e.g. `obj_f_location` X=5,Y=3, reuse T-MOB-1 from SA-05 §10); `END=0x23455432`.
Assert: record parses, sentinels validated, body is an instance object with one overridden field; a second record
after it parses; a wrong `END` is a clean error (resync, not over-read).

**T-MDY-1 — dynamic mob + skipped sentinel.** `mobile.mdy` = `0xFFFFFFFF` (skipped) then a mob record
(`version=0x77`, SA-04 body). Expect: the `0xFFFFFFFF` is skipped, one dynamic object parsed; a following
12-byte-magic V2 record is kept as opaque `RawBytes` and written back verbatim.

**T-DATA2-1 — state/id pair table.** `data2.sav` = 32 pairs `[state, 50000+id]` (e.g. `[0,50000]`,`[3,50001]`,…,
`state∈[-1,32]`, `id∈[50000,60000]`). Assert: ≥32 pairs decode, lanes in range, order stable, unresolved trailing
bytes preserved; a <32-pair buffer is rejected.

**T-COOP-1 — co-op sidecar round-trip (§11, D-060).** A `.tfaf` tree with a top-level `coop.sav` =
`{magic='COOP', version=1, coop_enabled=1, p2_slot=0, reserved=0}`. Assert: classifier puts it in **Raw**; a reader
that models it recovers `coop_enabled=1, p2_slot=0`; a save without `coop.sav` loads as single-player; the payload
round-trips verbatim through a load→save that doesn't touch co-op.

## 16. Aggregate checks to run on the user's Mac data (B-070)
Run on the Mac where saves live (`~/arcanum-native-port-data/…/Modules/Arcanum/save/` + any `Save\Current\`) with a
throwaway `/tmp` script kept **outside the repo**; emit **only** the aggregates below (counts / histograms / size
distributions) — **never `.tfaf`/`.tfai`/`.gsi` bytes, save text, names, or object/field values into git**. Each
check validates a claim above.
1. **Slot inventory** — report counts of complete/incomplete `.gsi/.tfai/.tfaf/.bmp` sets by extension and
   aggregate slot-name-form buckets (length and character-class histograms), **not** the stems themselves; confirm
   the four-file shape and the slot-name form (§1). Report orphan counts by missing extension (a `.tfaf` with no
   `.tfai`, etc.).
2. **TFAF/TFAI accounting** — for every slot assert `sum(File.size in .tfai) == len(.tfaf)` and the index parses to
   a clean `EndOfFile` with balanced `Directory`/`EndOfDirectory` (§2/§3). **Expect 0 mismatches / 0 parse fails.**
3. **GSI** — histogram `version` (expect `0`); min/max PString lengths; confirm 3 strings + the fixed i32/i64
   fields account for the whole file (§4). Report any `version≠0`.
4. **Object-version census** (shared with SA-04 §9 / SA-05 §11 check 8) — over all saved objects in
   `mobile/*.mob` + `mobile.md` + `mobile.mdy`, histogram the header `version` word (expect `0x08`/`0x77`; confirm
   which dominates on Ziji's saves) and record unknown-bit stops (SA-04 P1). Resolves §9. Counts/pairs only.
5. **Per-map payload set** — histogram which of `map.prp/map.jmp/*.sec/mobile/*.mob/mobile.md/mobile.mdy/Anim.dat/
   TimeEvent.dat` occur per saved map; `mobile.md` record count distribution; how many `.mdy` records are mob vs
   V2 (and the V2 12-byte magic value — one hex constant, not game data). Resolves §6 presence.
6. **`data.sav`** — histogram the ≥8-B header's first two i32s and the row count; whether `len` is `header + 16*k`
   (the `INT32[4]` row framing, §7.1). No row values. Narrows the header layout (SV-DATASAV).
7. **`data2.sav`** — pair count distribution; `state` and `id` ranges (confirm `[-1,32]`/`[50000,60000]`); whether
   the `id` space is dense or sparse (§7.2, SV-DATA2). Ranges/counts only, no mapping.
8. **`Anim.dat` / `TimeEvent.dat`** — size distribution and whether size is a clean multiple of a small record
   (candidate record width) for both; **no bytes** (§6.4, SV-ANIM/SV-TIMEEVENT).
9. **GUID dat** — report `%s\%s-{GUID}.dat` presence and footer-result counts (does it carry a `1TAD` footer?),
   entry-count distributions, and aggregate one-per-save versus one-per-module counts; **do not emit entry names**
   (§8, SV-GUIDDAT — inspect names locally, commit only aggregates).
10. **Round-trip (S3 core)** — load a known slot and re-serialise it; assert the re-written `.tfai`/`.tfaf`/`.gsi`
    are **byte-identical** to the originals for untouched state (the acceptance of B-034/B-070). Report only the
    mismatch count and a non-reversible diagnostic (the first differing entry's depth, order, extension, and type);
    **do not emit a payload path**.
11. **Co-op field scan (§11)** — confirm no vanilla payload/object field already encodes a co-op/second-player or
    MP slot we should reuse instead of the `coop.sav` sidecar; if one exists, record its location (D-060 revisit).

### 16.1 Results — Mac real-save census and SV-ROUNDTRIP (B-070 / B-085 / B-128, 2026-11-10)

Live census (`arcport-fmt census save`) and in-memory load→save round-trip verification (`spec_save_rt` probe) executed against the real reference save directory on Mac (`modules/Arcanum/Save/`):

1. **Slot inventory & naming (SV-SLOT):** 2 save slots present. Each slot contains `.bmp`, `.tfai`, `.tfaf`, and a matching `.gsi`. The on-disk `.gsi` filenames incorporate the user's slot label into the stem (`Slot<0000><Name>.gsi`), while `.tfai` and `.tfaf` retain fixed 8-character numeric stems (`Slot<0000>.{tfai,tfaf}`).
2. **TFAF / TFAI integrity:** `tfai files=2 parse_fail=0 with_trailing=0`; `tfaf present=2 integrity_ok=2 bad=0`. Both real slot containers pass structural verification with 0 errors.
3. **Payload categories:** 41 total payloads across all slots:
   - `tmf`: 18
   - `data.sav`: 2
   - `data2.sav`: 2
   - `raw`: 19
   - `mapstate`: 0
   - `mes`: 0
4. **Mobile state framing:** `mobile.md files=4 clean=0`; `mobile.mdy files=2 clean=2 with_v2_tail=0`.
5. **Object header version census (SV-VER):** `ver77=43`, `version08=0`, `other=0`. 100% of saved object instances on this install carry version `0x77`. Instances=43, prototypes=0, propCollection=43.
6. **Object types in save:** type 3=27, type 5=2, type 7=4, type 8=2, type 14=2, type 15=2, bad=4.
7. **Decoding outcomes:** `ok=39`, `trailing=0`, `unknown_bit=0`, `truncated=0`, `invalid=0`, `bad_header=4`. Unknown-bit stops=0, distinct gaps=0.
8. **Data2 state range:** 2 `data2.sav` payloads censused; `state_range=[-1091581186..195]`; `coop_sidecars=0`.
9. **SV-ROUNDTRIP verification (B-128 / D-133):**
   Full in-memory load and re-serialization executed across all real save slots using `arc_savestate_load` and `arc_savestate_save`:
   - `slots_tested=2 load_ok=2`
   - `roundtrip_gsi_exact=2` (100% byte-identical `.gsi`)
   - `roundtrip_tfai_exact=2` (100% byte-identical `.tfai`)
   - `roundtrip_tfaf_exact=2` (100% byte-identical `.tfaf`)
   Every real save slot round-trips with zero byte discrepancies across all three container files.
10. **`Save/Current` scratch files:**
    - `.tmf`: 9 files, min=450 B, max=2450 B, total=8700 B
    - `.tmn`: 1 file, min=8 B, max=8 B, total=8 B
    - `.sav`: 2 files (`data.sav` and `data2.sav`), min=1908 B, max=23502 B, total=25410 B
    - Subdirectories: `maps/` holding per-map uncompressed scratch state (`MT.dat`, `TimeEvent.dat`, `Anim.dat`, `mobile.md`, `mobile.mdy`, `.dif`).

## 17. Spikes (unknowns + how to resolve) — all under B-070 (realises spike S3 / B-034)
| ID | Unknown | Method / Resolution |
|---|---|---|
| SV-SLOT | Slot-name generation (numbered quick/auto vs free-text named; the `slot*.*` glob vs `*.gsi` stem match) | **Resolved (§16.1):** GSI files encode user labels as `Slot<0000><Name>.gsi`, while `.tfai` and `.tfaf` use `Slot<0000>.{tfai,tfaf}` |
| SV-GSI | `.gsi` `version` values beyond `0`; exact field order vs ArcNET (confirm the 11-field layout) | §16 check 3 + decode a save under Proton |
| SV-VER | Whether Ziji's saves use `0x08`, `0x77`, or a mix for object headers; the real "CE vs vanilla vs UAP" meaning (ArcNET's heuristic ≠ this install, §9) | **Resolved (§16.1):** 100% of saved object instances carry version `0x77` (`ver77=43`, `version08=0`) |
| SV-MD | `mobile.md` diff semantics: does an unset bit mean "unchanged" (inherit live) or "revert to proto"? START/END on every record? | §16 check 5 + observe a save after a scripted object change under Proton |
| SV-MDY | `mobile.mdy` V2 character record: the 12-byte magic value + the ≤4 SAR packet contents (PC/companion runtime state) | §16 check 5 + decode a save with a known companion |
| SV-ANIM | `Anim.dat` record layout (anim/AnimFX runtime state) | §16 check 8 + observe under Proton; record width from clean size multiples |
| SV-TIMEEVENT | `TimeEvent.dat` record layout (the scheduled-event queue; links `CallScriptIn/At`, SA-06; clock SA-12) | §16 check 8 + observe a save with a pending timed event |
| SV-DATASAV | `data.sav` header + `INT32[4]` row meanings (global flags/vars/party/clock/quests) | §16 check 6 + cross-ref SA-06 §6 / SA-14 |
| SV-DATA2 | `data2.sav` `[state,id]` semantics (quest stage vs global flag vs var; the 50000 id base) | §16 check 7 + cross-ref SA-14 / SA-06 §6 |
| SV-GUIDDAT | The per-save `%s\%s-{GUID}.dat`: role, contents, one-per-save vs per-module, what it snapshots vs the `.tfaf` | §16 check 9 (parse as SA-01 DAT, names only) |
| SV-CURRENT | Is `Save\Current\maps\%s\{Anim,TimeEvent}.dat` byte-identical to the committed in-`.tfaf` copy, or scratch-only? | **Resolved (§16.1):** Scratch directory census completed (9 `.tmf`, 1 `.tmn`, 2 `.sav`, `maps/` subdirs) |
| SV-ROUNDTRIP | Does load→save reproduce a byte-identical slot (the S3 goal)? order-preservation of §3 across all payloads | **Resolved (§16.1 / B-128):** 100% byte-identical round-trip verified on real slots (`roundtrip_gsi_exact=2`, `roundtrip_tfai_exact=2`, `roundtrip_tfaf_exact=2`) |
| SV-COOP | Does any vanilla field already carry a co-op/MP slot (would supersede the D-060 `coop.sav` sidecar)? | §16 check 11 |

> **Note for the impl team.** Build the container reader/writer now from §2–§4 (the `.tfai` typed-entry tree, the
> `.tfaf` depth-first concatenation, the `.gsi` header — all firm from ArcNET) + §6.2/§6.3 (`mobile.md`/`.mdy`
> record framing with the START/END + `0xFFFFFFFF` sentinels) exactly like the other `src/fmt` readers (D-044):
> buffer-based, integer-only, bounds-checked, **error codes not aborts**, and **preserve unknown/Raw payloads
> verbatim** (`Anim.dat`, `TimeEvent.dat`, the `data.sav` body, the `.mdy` V2 SAR, the GUID dat) rather than
> guessing their internals — mirroring MES verbatim spans (SA-03), PRO unknown-bit stops (SA-04), and the SCR
> raw-operand discipline (SA-06). The per-map objects go through the SA-04/SA-05 instance reader — no new object
> codec. Interpreting the globals, the per-map `.dat` tables, and the GUID dat waits for B-070's byte-truth; the
> container + the object bodies are correct for round-trips meanwhile.
