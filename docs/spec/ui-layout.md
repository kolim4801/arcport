# SA-11 · UI layout: screens, anchors, fonts at the 960×600 HighRes base

Facts-only spec (LEGAL §3) for **SA-11 / B-073**. It describes the original Arcanum user interface as it
runs at the **HighRes / UAP base resolution 960×600** (16:10, the handheld parity target, D-016), the model
by which panels and elements are placed, the font model, the `MainMenuArt`/`MenuPosition`/`Borders` selectors,
the scaling/pillarbox policy to the handheld screen, and input hit-rects. It is a **behaviour/layout reference**
for the impl team, not a pixel map: the exact per-element rectangles live in the mod's UI-layout constant
tables (patched `.data`, and `.rsrc`/ART resources) which are **not on this box**, so every concrete position,
offset, font id→file, and `MainMenuArt`/`MenuPosition` value→art mapping is marked **UNVERIFIED → B-073**.

**No decompiler code, no decompiler pseudo-code, no decompiler paraphrase.** The fenced blocks in §4 and §8
are **original model notation** written by the spec team (the anchored-rect and inverse-fit math the port
should implement) — they are derived from the layout *model*, not copied or paraphrased from decompiler
output. Function references are neutral descriptive names +
the engine's own log-string identifiers (facts, FINDINGS §3, uap-behaviour.md §2–§3). Spec role only. Build
the layout engine from the **model** here (anchored rects resolved per resolution + inverse-fit hit-testing,
§4/§8/§9), exactly as SA-06's reader was built from the firm byte layout before B-062 pinned the opcode
operands — keep positions data-driven and **do not hard-code** any rect until B-073 supplies the real table.

## Sources & method
- **HighRes config (facts, already in-repo):** `docs/settings-inventory.md` records the user's own
  `HighRes/config.ini` (sha256 `6598bc38…29da`) and `arcanum.cfg` (sha256 `0afdbbe5…1b34`) as
  **key names + values only** (paths/versions/hashes policy, LEGAL §6 — no game-asset bytes). The config keys
  this doc relies on come from there: `Width 960`, `Height 600`, `BitDepth 32`, `DialogFont 2`, `LogbookFont 1`,
  `MenuPosition 1`, `MainMenuArt 2`, `Borders 1`; `Windowed 0`, `Renderer 0` (software), `DoubleBuffer 1`,
  `DDrawWrapper 0`, `ShowFPS 0`; `ScrollFPS 60`, `ScrollDist 30`, `PreloadLimit 60`, `BroadcastLimit 20`,
  `Logos 1`, `Intro 1`.
- **REA facts (observation, LEGAL §3):** FINDINGS §3 UI module inventory — `MainMenu-UI`, `Intgame`
  (hotkeys, clock, spell-maintain), `WMapUI`/`WmapRnd` (world map + random encounters), `combat_ui`,
  `iso_interface`, `gameuilib`; the library `tig_art`/`tig_button`/`tig_mouse`/`tig_str`/`tig_palette`.
  `docs/spec/uap-behaviour.md` §2/§3/§9.1 grounds the HighRes UI-layout clusters by the engine's **own log
  strings**: `mainmenu_ui_create_window`, `iso_interface_create`, `intgame_clock_refresh`, `logbk_ui_create`,
  `gameuilib_init`, `MainMenu_UI`, `Matchmaker_UI`, `Compact_UI`, `Slide_UI`, `WMapUI__Blit`/`WorldMap`/
  `townmap`/`WMapUI__Zoomed_Blit`, `redraw_inven_fix_bad_inven`, `schematic_ui_create`, `written_ui_create`,
  `fate_ui_create`, `intgame_hotkeys`, `Had to shorten logbook entry`. The HighRes `.text` diff is the
  **adaptive-layout geometry** (uap-behaviour.md §3) and the attributable `.data` edits are **168 UI-layout
  constant tables** (per-element rect/coord/anchor, §9.1) — the data half of the re-layout.
- **Public mod changelog (behaviour, facts, cited not copied):** High Resolution Patch 1.5 (Drog Black Tooth,
  `terra-arcanum.com/drog/highres.html`, LEGAL §2) — arbitrary resolution with all interface elements adapting,
  cleaned-up borders (per-language border sets), Compact UI on F10, middle-screen menus anchored top/centre/
  bottom, centred splash, full-screen main-menu backgrounds, optional larger size-18 dialog font.
- **Sibling spec docs (facts):** `fmt-art.md` (ART frames/anim/palette; `Font` flag bit 2 = glyphs packed into
  frames; spikes A1 palette/AID, A3 glyph→frame mapping); `script-vm.md` §5 (the UI-opening action opcodes);
  `timing-model.md` (scroll/clock cadence, `intgame_clock_refresh`); `fmt-dlg.md`/SA-07 (dialogue UI);
  `player-owned-actions.md`/D-058 (co-op UI ownership); `vfs-order.md`/`fmt-mes.md` (`art/container/container.mes`,
  generated `mes\%s.mes`).
- **Port presentation decisions (facts):** D-006/D-016 (internal 960×600, 800×600 pillarboxed, fit+linear,
  60 Hz), D-032/D-043 (software composite → one streaming texture → linear-scaled quad; `src/core/present.c`
  `arc_present_fit`), D-039 (platform-independent integer input/action model + virtual cursor).
- **Not observed here (→ UNVERIFIED, B-073):** no HighRes UI **art** bytes, no `.data` UI-layout rect tables,
  and no font/border ART are on this box (`gamedata/` holds only the executables + gitignored REA output).
  Every concrete coordinate, element size, z-order, font-id→file, border-set→art, and
  `MainMenuArt`/`MenuPosition`/`DialogFont`/`LogbookFont` value→asset mapping below is therefore **inferred
  from the config keys + module/changelog facts and is UNVERIFIED** until the B-073 observation spike (run on
  the user's Mac data + the original under Proton; aggregates/screenshots-for-measurement only, never
  committed — LEGAL §6).

All coordinates in this doc are in the **internal surface** coordinate space (origin top-left, +x right,
+y down), **before** the display scale of §7. Integers unless noted.

## 1. Base resolution & the two layout sizes
The engine draws the whole UI into one internal ARGB surface at the configured resolution, then the port
scales that surface to the display (§7). Two sizes exist (D-010/D-016):

| Mode | Internal surface | Aspect | Config | Notes |
|---|---|---|---|---|
| Widescreen (parity default) | **960 × 600** | 16:10 | HighRes `Width 960 Height 600` | the handheld's measured config; SA-11's primary case |
| Narrow (option) | **800 × 600** | 4:3 | `--widescreen=0`, installer Q1 = no | base-game native resolution; **pillarboxed** to the display (§7) |

- `BitDepth 32` → the surface is 32-bit ARGB (matches the handheld's software renderer, `Renderer 0`;
  D-032 composes the same pixels).
- HighRes supports arbitrary resolutions on PC, but the port fixes the internal surface at 960×600 (or
  800×600) for render/timing parity (D-006/D-016) and scales up — it does **not** re-lay-out at 1920×1200.
  The adaptive-layout code (uap-behaviour.md §3) is still the model for **how** element rects are derived from
  the active surface size (§4), so the port computes the 960×600 (or 800×600) layout once and reuses it.
- **Whether HighRes data supports the 800×600 narrow layout at all** was spike **S5 / B-032** (conflict C11).
  **Resolved (B-032 / B-083)**: byte-truth inspection of `<modded>` confirms HighRes data natively supports
  800×600. `HighRes/config.ini` explicitly designates 800×600 as the original baseline (`Width = 960 // original: 800`,
  `Height = 600 // original: 600`); `ArcanumZHighRes.dat` provides `art/interface/mainmenuback.art` at 800×600;
  `ArcanumZHighResBorders.dat` interface panels are designed around an 800-pixel-wide core (800×400 full panels,
  800×159 HUD bars); and vanilla 800×600 art in `tig.dat` and `Arcanum1..4.dat` is preserved across the VFS overlay.
  The narrow 800×600 mode is natively supported and pillarboxed to modern displays via `arc_present_fit` (D-006/D-016/D-032).

## 2. Screen / panel inventory
Each screen is a distinct UI state owned by a named engine module (grounding = the engine's own create/draw
log strings, uap-behaviour.md §2–§3; FINDINGS §3). Positions are the §4 model; concrete rects **UNVERIFIED →
B-073**.

### 2.1 Front-end (no map loaded)
| Screen | Module / grounding string | Contents | Notes |
|---|---|---|---|
| **Main menu** | `MainMenu-UI` / `mainmenu_ui_create_window`, `MainMenu_UI` | full-screen backdrop (`MainMenuArt`, §6) + menu buttons (New/Load/Options/Credits/Quit), version/about text (`Unofficial Patch 2.0.2` identity string, uap-behaviour.md §9.1) | menu button block anchored per `MenuPosition` (§5); splash centred; logos/intro gated by `Logos`/`Intro` |
| **Options / settings** | `gameuilib` (`gameuilib_init`) + `arcanum.cfg` fields | sound/voice/effects volume, difficulty, violence filter, text-floaters, auto-attack, combat taunts, etc. (the `arcanum.cfg` keys, settings-inventory.md) | config-driven; no command-line prompts (HighRes, uap-behaviour.md §4) |
| **Load/Save slot UI** | `gameuilib` + save container (SA-17) | slot cards with `.gsi` header info + `.bmp` thumbnail (fmt-save.md) | P1-only in co-op (D-058) |
| **Matchmaker** | `Matchmaker_UI` | original TCP multiplayer lobby (FINDINGS §7) | **out of scope** for couch co-op (D-012); listed for completeness only |

### 2.2 In-game isometric interface
| Screen / panel | Module / grounding string | Contents | Notes |
|---|---|---|---|
| **World view (iso)** | `iso_interface` / `iso_interface_create` | the scrolling isometric map viewport (terrain + objects, SA-05/SA-10); the largest rect | scroll cadence `ScrollFPS`/`ScrollDist` (SA-12); co-op camera is P1-centred (D-024/D-040) |
| **Interface bar / HUD** | `Intgame` (`intgame_clock_refresh`, `intgame_hotkeys`) | hotbar / quick-slots (D-pad 1–4, settings-inventory input map), action-point (AP) bar, the game clock, hit-point/fatigue, spell-maintain indicators, message-log line | the bottom/edge interface; **Compact UI** toggle on F10 (§3) |
| **Hotkeys / quickslots** | `intgame_hotkeys` + `.data` hotkey table (37 B, uap-behaviour.md §9.1) | 1–4 quick-slot bindings + hotkey actions | bindings table is UI data (§9.1) |
| **Combat overlay** | `combat_ui` | turn/initiative, AP during turn-based, targeting reticle | RT ↔ TB toggle (Start, settings-inventory); combat rules = data (SA-08) |

### 2.3 Full/secondary windows (over the world view)
| Screen | Module / grounding string | Contents | Notes |
|---|---|---|---|
| **Inventory** | `redraw_inven_fix_bad_inven` | paper-doll equip slots + item grid + gold; container panel when a container is open (`art/container/container.mes`) | one overlay at a time, P1 priority in co-op (D-058) |
| **Character sheet** | `gameuilib` (character/skills/stats) | attributes, skills, spells/tech, level-up | mapped to Y-hold "character" on the handheld |
| **Logbook / journal** | `logbk_ui_create` (`Had to shorten logbook entry`) | quest log, rumours, notes (SA-14) | entry text can be truncated (the shorten log string) |
| **Dialogue** | dialogue UI + `.dlg` (SA-07/fmt-dlg.md) | NPC line + numbered PC reply options; barter/training sub-modes | **story UI, P1-only** (D-058); SA-07 owns record/flow |
| **World map** | `WMapUI` (`WMapUI__Blit`, `WMapUI__Zoomed_Blit`, `WorldMap`) | continent map, travel, markers (SA-18); `townmap` overlay | random encounters `WmapRnd` |
| **Written / book UI** | `written_ui_create` | book/sign/image reading (SA-06 `WrittenUiStartBook`/`StartWrittenUi`/`WrittenUiStartImage`) | opened by script action (script-vm.md §5.2) |
| **Schematic UI** | `schematic_ui_create` | tech schematic / crafting view (SA-06 `StartSchematicUi`) | |
| **Fate UI** | `fate_ui_create` | fate-point spend UI (SA-06 `GrantOneFatePoint`) | |
| **End-game slides** | `Slide_UI` | story slideshow (SA-06 `QueueSlide`/`EndGameAndPlaySlides`) | |

All of §2.2/§2.3 are drawn into the same internal surface; secondary windows are modal or semi-modal over the
world view. The **z-order / modality rules** (which overlays coexist, which are exclusive, story-UI priority)
are the §9 model; the exact stack is **UNVERIFIED → B-073** beyond D-058's "one inventory/character overlay at
a time, story UI takes priority".

## 3. Full vs Compact UI (F10)
HighRes adds a **Compact UI** toggled any time with **F10** (changelog; `Compact_UI` string, uap-behaviour.md
§2/§3). Two layout presets exist for the in-game interface (§2.2): *full* (larger interface bar) and *compact*
(smaller footprint, more world view). Toggling re-resolves element rects (§4); both presets must stay fully
on-surface at 960×600 and 800×600. The exact element deltas between presets are **UNVERIFIED → B-073**. The
port treats F10 as a UI-mode input action (D-039) that triggers a layout recompute (§4, compute-once, §10).

## 4. Anchor / position model (how rects are derived)
The HighRes behaviour is **resolution-adaptive layout** (uap-behaviour.md §3, T-UAP-1): interface elements are
re-laid-out per resolution, not drawn at fixed 640×480/800×600 offsets. The data half is the 168 UI-layout
`.data` constant tables (regularly-strided per-element records — rect/coord/anchor, uap-behaviour.md §9.1).
The port reproduces this with an explicit **anchored-rect model** (do not hard-code pixel positions):

Each UI element is described by a record resolved against the active surface `(W, H)`:

```
element := { anchor, dx, dy, w, h[, scale_mode] }
  anchor ∈ { TopLeft, Top, TopRight, Left, Center, Right, BottomLeft, Bottom, BottomRight }
  (dx, dy) = integer offset from the anchor origin (may be negative)
  (w, h)   = element size in internal pixels
resolved rect:
  ax = anchor_x(anchor, W)          # 0, W/2, or W for left/center/right columns
  ay = anchor_y(anchor, H)          # 0, H/2, or H for top/center/bottom rows
  x  = ax - align_x(anchor, w) + dx # align so the element's own edge/centre meets the anchor
  y  = ay - align_y(anchor, h) + dy
```

- **Edge-anchored** elements (interface bar, AP bar) keep a fixed size and stick to an edge, so widescreen
  adds width to the world view, not to the bar — matching "all interface elements adapt to the chosen
  resolution" without stretching art.
- **Centre-anchored** elements (dialogue pane, splash, modal windows) sit centred; `MenuPosition` (§5) moves
  the main-menu button block between top/centre/bottom anchors.
- Resolution/UI-mode changes (startup, the §7 size, F10) trigger one recompute; the resolved rect table is
  cached and reused every frame (§10, VIM1S). No per-frame geometry.
- **UNVERIFIED → B-073:** the real per-element `{anchor, dx, dy, w, h}` values (they are the `.data` tables,
  not on this box), whether the engine anchors by element-edge or element-centre per element, and the exact
  list of elements in the full/compact presets. The *model* (anchored rects resolved per surface, recomputed
  on change) is the firm part; the *table* is the spike. This mirrors the SA-02 ART reader using file-order
  indices until A6, and the SA-04 PRO reader's resolver callback — build the resolver now, fill the table at
  B-073.

## 5. HighRes layout selector keys
From `HighRes/config.ini` (settings-inventory.md). Key **names + the handheld's values** are facts; the
**value→effect mappings** are inferred from the changelog and are UNVERIFIED (B-073).

| Key | Handheld value | Governs | Mapping (inferred, UNVERIFIED → B-073) |
|---|---|---|---|
| `Width` / `Height` | 960 / 600 | internal surface size (§1) | firm (these are the surface dims) |
| `BitDepth` | 32 | ARGB surface | firm |
| `MenuPosition` | 1 | middle-screen menu anchor (§4 Center column) | `0/1/2` ⇒ top / centre / bottom (changelog "anchored top/centre/bottom"); which integer is which is UNVERIFIED |
| `MainMenuArt` | 2 | which full-screen main-menu backdrop (§6) | index into the HighRes backdrop set; value→art id UNVERIFIED |
| `Borders` | 1 | UI border/frame art set (per language) | `1` ⇒ English border set (changelog lists EN/FR/DE/RU); value→set UNVERIFIED |
| `DialogFont` | 2 | dialogue/body font (§6 fonts) | font id/size selector (incl. HighRes size-18 remaster); value→font UNVERIFIED |
| `LogbookFont` | 1 | logbook/journal font (§6) | font id selector; value→font UNVERIFIED |

Read these **once at startup** as integers (uap-behaviour.md §11); none is a per-frame value. The port's own
config carries equivalents (installer writes resolution/input/co-op, `docs/plan/installer.md`); the HighRes
keys above map onto the port's UI config.

## 6. MainMenuArt & the front-end backdrops
- **`MainMenuArt`** selects among HighRes's **full-screen main-menu background** art (changelog: "full-screen
  main-menu backgrounds (several backdrops)"). The handheld's value is `2`. The backdrop is an ART frame
  (SA-02) loaded through the VFS; it fills the surface and the menu button block (anchored per `MenuPosition`,
  §5) draws over it. The value→art-id table and the number of backdrops are **UNVERIFIED → B-073**.
- **Splash screens are centred** (changelog); `Logos 1` / `Intro 1` gate whether the Troika/Sierra logos and
  the intro play before the menu — UAP can skip the logos (uap-behaviour.md §4, T-UAP-3). The port reproduces
  the skip as a startup-state transition (launch → main menu without a logo scene), not a byte-patch.
- **Borders** (`Borders 1`): the HighRes full-size UI border/frame art set, selected per language. English on
  the handheld. These are new `.rsrc`/ART resources (uap-behaviour.md §8/§9.1) flowing through the normal ART
  path (§10).

## 7. Scaling / pillarbox policy to the handheld screen (B-032 / C11)
The port renders the UI at the internal surface size (§1), then presents one scaled quad — identical to the
handheld's `gamescope -w 960 -h 600 -W 1920 -H 1200 -S fit -F linear -r 60` (settings-inventory.md, D-006).

- **Compositor → one streaming texture → GPU linear-scaled quad** (D-032/D-043). The scene (incl. all UI) is
  composed in software into the 960×600 (or 800×600) ARGB surface; the GPU only scales.
- **Fit rect** = `arc_present_fit(render_w, render_h, out_w, out_h)` (`src/core/present.c`): preserves aspect,
  centres, letterbox/pillarbox as needed (integer math). 960×600 → 1920×1200 is an exact 2× with **no**
  pillarbox; **800×600 (narrow) → a 16:10 display is pillarboxed** (black bars left/right), aspect kept
  (parity.md). 60 Hz cap; `DoubleBuffer`/vsync.
- **UI is laid out in internal coordinates only.** The display scale is uniform and applied *after* layout, so
  the UI never re-flows for the output resolution — this is what preserves the handheld's exact look (D-016).
  Hit-testing therefore happens in internal coords after the inverse transform (§8).
- **B-032 / S5 (C11):** whether HighRes data supports the 800×600 narrow layout, or whether narrow must fall
  back to the original base-game 800×600 UI pillarboxed, is the open spike; the fit/pillarbox math above holds
  for either (only the element rect table differs). → B-073/B-032.

## 8. Input hit-rects
The platform-independent input layer (D-039, `src/input/`) produces an integer **virtual cursor** in **output
device** pixels (mouse, gamepad virtual cursor, or touch — all co-active per D-018). UI hit-testing maps that
cursor back into the internal surface and tests against the §4 element rects:

```
inverse-fit map (device → internal):
  fit = arc_present_fit(W, H, out_w, out_h)     # the §7 rect, origin (fit.x, fit.y), size (fit.w, fit.h)
  (fit.w <= 0 or fit.h <= 0 ⇒ no hit)           # empty fit rect (degenerate dims, T-UI-3) — never divide
  ix = (cursor_x - fit.x) * W / fit.w           # integer; clamp to [0, W)
  iy = (cursor_y - fit.y) * H / fit.h           # integer; clamp to [0, H)
  (cursor outside fit ⇒ no hit, i.e. in a pillarbox bar)
hit-test:
  topmost element whose resolved rect contains (ix, iy), respecting z-order/modality (§9)
```

- Hit-rects are the element rects of §4 (same table), so there is a **single source of truth** for draw and
  hit — no second coordinate list to drift. Buttons (`tig_button`) and the iso world view each own hit regions.
- The map is **integer-only** (no float), matching the deterministic input core (D-039, D-025/D-026); the
  divide uses the §7 fit rect so it is correct for both exact-2× and pillarboxed cases.
- **UNVERIFIED → B-073:** the exact hit regions (they follow the §4 rect table), any hit-rects that differ
  from the visible art (e.g. slightly inflated click targets), and the drag/hold hot-zones for item drag
  (the input-layer timing is specified in D-039; the *regions* are UI data).

### 8.1 Deterministic input replay script format (`--input-script`)
Headless input replay uses a line-oriented plain-text format (`--input-script FILE`, D-124).
Comments begin with `#` and empty lines are skipped.
Each event line has the schema:
`t_ms kind args...`

Supported event kinds:
- `key_down <name>` / `key_up <name>`: Key press or release event. `<name>` is a key name from `arc_bindings` (`w`, `a`, `s`, `d`, `up`, `down`, `left`, `right`, etc.).
- `mouse_move <x> <y>`: Mouse motion in render-space coordinates.
- `mouse_down <button> <x> <y>` / `mouse_up <button> <x> <y>`: Mouse click edge. `<button>` is `left`, `right`, `middle` or `0`, `1`, `2`. Coordinates are in render pixels.
- `finger_down <id> <x> <y>` / `finger_move <id> <x> <y>` / `finger_up <id> <x> <y>`: Touch contact event with numeric finger identifier `id`.
- `pad_button <player> <button> <value>`: Gamepad button edge. `<player>` is `0` or `1` (`ARC_P1` / `ARC_P2`). `<button>` is a pad button name (`a`, `b`, `x`, `y`, `dpad_up`, etc.). `<value>` is `1` for pressed or `0` for released.
- `pad_axis <player> <axis> <value>`: Gamepad axis movement. `<player>` is `0` or `1`. `<axis>` is `lx`, `ly`, `rx`, or `ry`. `<value>` is an integer in `-32768..32767`.

Syntax errors cause immediate termination with exit code 2 and emit the 1-based line number on stderr without printing file paths. Events are fed into the action translators on a fixed 16 ms logic clock tick.

## 9. Z-order, modality & co-op UI ownership
- **Stacking:** world view (bottom) → interface bar/HUD → secondary windows (§2.3) → dialogue/story UI (top).
  Only one inventory/character overlay is up at a time (D-058). The full stack and which overlays may coexist
  is **UNVERIFIED → B-073** beyond this.
- **Co-op UI ownership (D-058 / SA-19, `player-owned-actions.md`):** P1 owns all **story UI** — dialogue,
  quest choices, story barter, world-map travel, save/load; P2 sees the shared UI but **cannot open, operate,
  close, or queue** actions through it, and its input to story UI is **locked out and un-queued**. P2 owns the
  permitted actions of its assigned companion. Inventory/character overlays are one-at-a-time with **P1
  priority**; story UI takes priority over them. Dialogue-free non-story barter is permitted for P2; any
  dialogue gives authority to P1. The hit-test (§8) therefore carries the player id and rejects P2 hits on
  story-UI rects. Exact per-widget ownership granularity is SA-19's open spike (D-058).

## 10. VIM1S lean impl notes (per `docs/plan/perf-budget.md`, D-031..D-036)
- **Layout is compute-once, not per-frame** (uap-behaviour.md §11). Resolve the §4 rect table only on a
  resolution/UI-mode change (startup, §7 size select, F10 compact toggle); cache it and reuse every frame. On
  the in-order A35 the per-frame cost stays the one 960×600 software composite + single upload already
  budgeted (D-032) — no per-frame geometry math, no float.
- **Config read once at startup** — integer fields only (`§5` keys, anchors, toggles); no per-frame parsing;
  inside the ≤5 s cold-start target.
- **Font and border/backdrop art** flow through the normal ART path (SA-02) and the decoded-art LRU
  (`arc_cache`, D-034/D-047). Main-menu backdrops and border sets are a handful of large-ish frames: **pin**
  them while their screen is up, **release on transition** (`arc_cache_trim`). Glyph frames of the active font
  stay resident while text is drawn (§11), evicted per-facing/per-frame like any ART (fmt-art.md §8).
- **Hit-testing is a handful of integer rect tests per event** (§8) — negligible; no per-frame work when idle.
- Co-op adds **no second render target** (D-035): the P2 cursor and any P2 marker write the same 960×600
  surface; UI overhead is a player-id check in the hit-test.

## 11. Font model
- **Fonts are ART (SA-02).** `fmt-art.md` §2.1 defines the `Font` flag (bit 2, `0x4`) — "glyphs packed into
  frames": a font file is an ART whose frames are glyph bitmaps. The byte-truth census (**B-073**) across
  the modded VFS confirms exactly **35 Font-flagged files**:
  - 33 in `root:Arcanum1.dat` (`art/interface/*font.art`)
  - 1 in `tig:tig.dat` (`art/morph15font.art`)
  - 1 in `root:ArcanumZHighRes.dat` (`art/interface/intcedit.art` — HighRes remastered font)
  - **Flags:** 100 % (35/35) have flags `0x5` (`ARC_ART_FLAG_STATIC | ARC_ART_FLAG_FONT`).
  - **Frame count histogram:** 100 % (35/35) have exactly **225 frames** (0 have 256 or any other count).
    The 225 frames correspond to ASCII codes 32..255 (224 glyphs + 1 space/boundary, arranged in a 15×15 glyph cell map).
  - **Glyph metrics:** width range across all frames is `[1, 192]` px; height range is `[7, 186]` px.
  Text is drawn by the `tig_str` parser/renderer (FINDINGS §3) blitting glyph frames through the palette path.
- **Font selection** is config-driven: `DialogFont` (dialogue/body) and `LogbookFont` (logbook) select among
  the font ART (§5); HighRes adds the optional **remastered size-18 dialog font** (`art/interface/intcedit.art` in
  `ArcanumZHighRes.dat`, 225 frames, size 34,845 bytes, frame 0 dimension 2×23 px). Value→font-ART
  mapping is **UNVERIFIED → B-073**.
- **Glyph → frame mapping is OPEN.** How a character code (the DLG/MES text is single-byte, **provisionally
  cp1252 / the game's code page — unverified, fmt-mes.md spike M4 / B-068/B-069**) maps to a glyph frame index, the per-glyph advance/kerning, baseline, and whether the `Font`
  ART uses the per-frame `deltaX/deltaY` (fmt-art.md A2) for advance are **not resolved here** — this is
  fmt-art.md spike **A3** (glyph→frame mapping + runtime direction/Static use) and its Mac probe **B-068**.
  SA-11 adds the UI-side consumer questions (which font id is dialogue vs logbook vs interface; size-18
  remaster) to the same spike cluster → **B-073** cross-refs A3/B-068.
- **Text layout** (wrapping, the logbook "shorten entry" truncation, floater duration from `arcanum.cfg`
  `text duration`) is driven by the font metrics above; UNVERIFIED pending B-073/B-068.
- **Palette / recolour:** glyph and UI art use the BPP-aware palette path (`tig_palette`, fmt-art.md); the
  HighRes AID/palette-slot ranges for UI art are fmt-art.md spike **A1** (cross-ref SA-11) → B-073.

## 12. UAP / HighRes differences (what SA-11 must reproduce, not replay)
- The HighRes layout/geometry is an **engine feature** in the port (adaptive anchored rects, §4), **not** a
  byte-patch replay (D-052/D-055): the port computes the 960×600/800×600 layout itself. The 168 UI-layout
  `.data` tables + the new border/backdrop/font `.rsrc` art are **data** the port loads (uap-behaviour.md §8).
- Border sets, full-screen main-menu backdrops, Compact UI (F10), middle-screen menu anchoring, centred
  splash, larger dialog font, config-driven (no command-line) options and the logo skip are the HighRes/UAP
  front-end behaviours (§3/§5/§6); each is reproduced from config + mod art, per the uap-behaviour.md mapping.
- The `.scr` UI-opening actions (`WrittenUiStartBook`, `StartSchematicUi`, `WrittenUiStartImage`,
  `fate_ui`, `QueueSlide`/`EndGameAndPlaySlides`) drive §2.3 windows (script-vm.md §5.2) — the UI layer only
  owns their layout/hit-rects, not the trigger logic.

## 13. Implementer acceptance tests (synthetic fixtures — no game data)
All fixtures are tiny hand-authored tables + rects; no DATs, no mod exe, no art. They test the **model**
(§4/§7/§8/§9), which is buildable now; the real rect/font tables are B-073.

**T-UI-1 — anchor resolution at both base sizes.** A fixture element table with one element per anchor
(TopLeft…BottomRight + Center). Resolve against 960×600 and 800×600. Assert each resolved rect is fully
on-surface, edge-anchored elements keep their size and touch the correct edge, and the centre element is
centred (`x == (W-w)/2`, `y == (H-h)/2`) at both sizes. (Guards §4 + T-UAP-1.)

**T-UI-2 — no hard-coded offsets.** With the same table, assert a widescreen (960) layout differs from the
narrow (800) layout **only** by the resolution-dependent anchor math (right/centre/bottom elements move by the
Δwidth/Δheight; top-left elements do not). Assert no element is placed at a literal 640×480/800×600 offset.

**T-UI-3 — pillarbox fit math.** Call `arc_present_fit`: 960×600→1920×1200 ⇒ rect `{0,0,1920,1200}` (exact 2×,
no bars); 800×600→1920×1200 ⇒ pillarboxed rect (centred, `w = 1200*800/600 = 1600`, `x = 160`, aspect kept);
degenerate zero/negative inputs ⇒ empty rect. (Mirrors parity.md; reuses the existing unit.)

**T-UI-4 — inverse-fit hit-test.** Given a fit rect, map device cursor coords back to internal coords (§8):
a click at the centre of the output maps to the surface centre; a click inside a pillarbox bar (800×600 case,
`x < 160`) yields **no hit**; the four corners of the fit rect map to the four surface corners (±1 px). Then
hit-test a 2-element fixture and assert the topmost element wins on overlap (z-order).

**T-UI-5 — Compact UI toggle.** Two presets (full/compact) for one interface-bar fixture; assert an F10 action
switches presets, the element rects differ between modes, and both presets stay fully on-surface at 960×600
and 800×600. (Guards §3; mirrors T-UAP-4.)

**T-UI-6 — MenuPosition anchoring.** A main-menu button-block fixture; assert `MenuPosition` 0/1/2 selects the
top/centre/bottom **anchor** (the block's vertical placement changes, horizontal centring unchanged) and the
block stays on-surface at both sizes. (Value→anchor mapping is UNVERIFIED → test asserts the three distinct
placements, not which integer is which.)

**T-UI-7 — font glyph lookup stub.** A synthetic `Font`-flagged ART fixture (SA-02 T-ART style) with N glyph
frames + a trivial code→frame map; assert the text renderer requests glyph frame `map[c]` for each code `c`,
advances the pen by the per-glyph width, and never reads out of range for an unmapped code (clean fallback,
no guess — matching the SA-06 unknown-opcode stop discipline). (Guards §11; the real code→frame map is B-073.)

**T-UI-8 — co-op story-UI lockout.** Hit-test a dialogue (story) rect and an inventory rect with a player id.
Assert a **P2** hit on the story rect is rejected/un-queued while a P1 hit is accepted; a P2 hit on a permitted
companion-action rect is accepted; only one of inventory/character is open at a time with P1 priority. (Guards
§9 / D-058.)

**T-UI-9 — layout recompute is compute-once.** Resolve the table, then present several frames without a
resolution/mode change; assert the rect table is computed exactly once (a recompute counter stays 1) and a
size change or F10 bumps it to 2. (Guards §10 VIM1S.)

## 14. Aggregate checks to run on the user's Mac data + Proton (B-073)
Run where the mod data + original live (`~/arcanum-native-port-data/`, under Proton, Art. 5(3)); throwaway
`/tmp` scripts **outside** the repo; emit **aggregates / measurements only** — never UI art bytes, font
glyphs, rect-table values, or screenshots into git (LEGAL §6). Each resolves a claim above.
1. **HighRes config** — **RESOLVED (B-073)**: key domains confirmed from `config.ini`:
   - Basic: `Width` (integer >= 800), `Height` (integer >= 600), `BitDepth` (16, 32), `DialogFont` (0 = size 12, 1 = size 14, 2 = size 18), `LogbookFont` (0 = size 12, 1 = size 14), `MenuPosition` (0 = top, 1 = center, 2 = bottom), `MainMenuArt` (0 = black, 1 = fade to black, 2 = wood), `Borders` (0 = off, 1 = on via `ArcanumZHighResBorders.dat`).
   - Graphics: `Windowed` (0, 1), `Renderer` (0 = software, 1 = hardware), `DoubleBuffer` (0, 1), `DDrawWrapper` (0, 1), `ShowFPS` (0, 1).
   - Advanced: `ScrollFPS` (1..255, default 60), `ScrollDist` (0..255, default 30), `PreloadLimit` (1..255, default 60), `BroadcastLimit` (1..255, default 20), `Logos` (0, 1), `Intro` (0, 1).
2. **`MainMenuArt` → art** — observe which ART/backdrop each `MainMenuArt` value loads; count the backdrops;
   confirm it fills the surface and the menu block anchors over it. (§6) Report the art **id** only, not pixels.
3. **MenuPosition** — observe the menu-block placement for each value; confirm top/centre/bottom; pin the
   integer→anchor mapping. (§5)
4. **Element rect table** — from the mod's UI-layout data (the `.data` tables / HighRes layout resources),
   extract the per-element `{anchor, dx, dy, w, h}` at 960×600 and 800×600; verify every resolved rect is
   on-surface; confirm edge vs centre anchoring per element. Report counts/ranges only. (§4)
5. **Compact UI** — diff full vs compact element rects (F10); confirm both on-surface. (§3)
6. **Fonts** — **RESOLVED (B-073)**: 35 Font-flagged (`0x4`) ART files across VFS (33 in `root:Arcanum1.dat`, 1 in `tig:tig.dat`, 1 in `root:ArcanumZHighRes.dat`). 100 % (35/35) have flags `0x5` (`Static | Font`). 100 % (35/35) have exactly **225 frames** (0 have 256 or other). Glyph width range `[1, 192]` px, height range `[7, 186]` px. Size-18 remaster is `art/interface/intcedit.art` in `ArcanumZHighRes.dat` (225 frames, size 34,845 bytes, f0_dim 2×23 px). (§11)
7. **Borders** — **RESOLVED (B-073)**: `ArcanumZHighResBorders.dat` contains exactly 40 entries. Full-width interface panels are 800 px wide (800×400 for character creation, character maintenance, map, options, save/load, schematics; 800×159 for bottom interface/creation bars). Modular panels: 358×400, 358×243, 358×266, 442×400, 668×400, 635×400, 165×400, 132×400, 89×89. (§6)
8. **Hit-rects** — observe where clicks register vs the visible art (any inflated/offset click targets);
   confirm the inverse-fit map matches the engine. (§8)
9. **Z-order / modality** — observe which overlays coexist and the story-UI priority (corroborate D-058). (§9)
10. **800×600 support (S5/B-032)** — **RESOLVED (B-032 / B-083)**: HighRes 1.5 data fully supports 800×600. `config.ini` explicitly recognizes 800×600 as the original baseline; `ArcanumZHighRes.dat` provides native 800×600 `mainmenuback.art`; `ArcanumZHighResBorders.dat` panels are built around 800-pixel widths; base 800×600 art in `tig.dat` and `Arcanum1..4.dat` is preserved across the VFS overlay. Narrow mode (`--widescreen=0`) is first-class and pillarboxed via `arc_present_fit`. (§1/§7)

## 15. Spikes (unknowns + how to resolve) — all under B-073 unless noted
| ID | Unknown | Method / owner |
|---|---|---|
| **B-073** | the §4 per-element rect table (positions/sizes/anchors, full + compact), §5 value→effect mappings (`MenuPosition`/`MainMenuArt`), §6 backdrop set, §9 z-order/modality stack, §8 exact hit-rects (Font metrics, borders, HighRes config domain RESOLVED) | §14 aggregate checks on the Mac data + observe the original under Proton (facts only, no bytes/pixels into git); fold measured values into the config-driven tables — no algorithm change (like SA-12's measured rates) |
| A3 / B-068 | `Font` ART glyph→frame mapping + per-glyph advance/kerning/baseline + Static/Font runtime use (fmt-art.md) | fmt-art.md A3; Mac decode/oracle probe B-068 — **shared** with SA-11 §11/§14-6 |
| A1 | HighRes AID / palette-slot ranges for recoloured UI/critter art (fmt-art.md) | observe under Proton; cross-ref SA-11 (fmt-art.md A1) |
| **S5 / B-032** | **RESOLVED (B-032 / B-083)**: UAP/HighRes data natively supports 800×600 (original baseline resolution); HighRes config, 800-wide border panels, 800×600 menu art, and vanilla VFS layers all align. Closed. | Folded into SA-11 §1/§7 + `uap-layout.md` (SA-20) + installer.md; closes C11 |
| SA-19 / D-058 | per-widget co-op UI ownership granularity (story vs companion actions) | `player-owned-actions.md` spikes SA19-S1..S4 |
| SA-07 | dialogue UI record/flow/grouping (the window SA-11 lays out) | `fmt-dlg.md` / B-069 |

> **Note for the impl team.** Build the layout engine now from §4/§7/§8: an anchored-rect resolver over a
> **data table** (do not hard-code any pixel position), the `arc_present_fit` inverse map for hit-testing
> (`src/core/present.c` already provides the forward fit), compute-once caching (§10), and the player-id
> lockout (§9). Keep every rect, font id, and menu value as config/data; fill the real table from B-073.
> This mirrors fmt-art.md's file-order index (A6) and fmt-pro.md's resolver callback (P1): the resolver is
> correct regardless of the eventual values, and nothing is guessed.

## 16. Decision recorded
**D-063** — SA-11 UI layout (`docs/spec/ui-layout.md`): the port reproduces the original 960×600 (parity) /
800×600 (option) HighRes interface as an **engine feature** — a resolution-adaptive **anchored-rect layout
model** (§4) resolved per internal-surface size and **cached compute-once** (§10), drawn into the internal
software surface and presented via `arc_present_fit` (fit + linear, pillarboxed for narrow; §7, D-006/D-016/
D-032), with hit-testing in internal coordinates via the inverse-fit map (§8) and a player-id story-UI lockout
for co-op (§9, D-058). Fonts are `Font`-flagged ART (§11); `MainMenuArt`/`MenuPosition`/`Borders`/`DialogFont`/
`LogbookFont` are startup config selectors (§5/§6). It does **not** replay the HighRes exe byte-patch (D-052/
D-055): the real per-element rect tables, font glyph maps, and config value→asset mappings are mod **data**/
art and are **UNVERIFIED on this box → B-073** (shared with fmt-art.md A3/A1-B-068 and S5/B-032). · Gives the
M2 impl team a buildable, reviewable layout engine without inventing positions or quoting game art (LEGAL §3);
the UI tables/art live on the user's Mac, not this box. · Rejected: hard-code the HighRes pixel positions
(unverified, not clean-room) / stretch the UI to the output resolution (breaks the handheld look, D-016). ·
Role: spec. · (Numbered **D-063** per the ID reserved for this task; B-073 reserved for the follow-up spike.)
