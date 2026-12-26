# SA-21 · UAP / HighRes executable patch runs → behaviour

Facts-only spec (LEGAL §3) for B-020 step 2. This doc maps the UAP 2.0.2 + HighRes 1.5
executable byte-patches (the runs catalogued in `docs/re/FINDINGS.md §5 / §5.1`) to the
functions they touch and describes **what changes for the player**, in plain words, grouped by
subsystem. It is a *behaviour reference* for the impl team, **not** a patch to apply: the native
engine reproduces the mods' behaviour from the installed mod data + config (D-008, D-052), it does
**not** replay the Windows `.exe` byte-patch.

**No code, no pseudo-code, no decompiler paraphrase.** Function references are neutral descriptive
names + address ranges only. Spec role only.

## Sources & method
- **REA facts (primary):** `docs/re/FINDINGS.md §2–§5` — the UAP `Arcanum.exe` vs vanilla GOG
  `Arcanum-gog-original.exe` byte-diff (234 merged `.text` runs / 1940 B, 395 `.data` runs / 1001 B,
  `.rsrc` grown 0x2798→0xCCD0, `.rdata` unchanged size), the per-function run table (§5.1), the
  cluster map, and the engine-module string inventory (§3).
- **B-063 byte-truth (this box, 2026-10-30):** the user's own binaries **and** the gitignored REA
  output are present on this box (`gamedata/Arcanum.exe` sha256 `ad7147b5…3714134`;
  `gamedata/rea/decomp-uap/` = Ghidra 12.1.4 `decompile-all`, 4500 bodies + per-function index, plus
  the `.text`/`.data`/`.rdata` byte-diff in `gamedata/rea/pe-notes.txt`). For B-063 the diff runs
  were re-resolved against the Ghidra function-body table and the function cross-references were read
  for **facts only** — function entry VAs, body ranges, call edges, and the engine's own log/error
  identifier strings (the same kind of structural fact FINDINGS §3 already records). **No decompiler
  pseudo-code is copied or paraphrased; no bytes are quoted beyond offsets/sizes.** The REA output
  stays box-only (LEGAL §3-4, `.gitignore`); only the facts below enter the doc.
- **Public mod changelogs (behaviour, facts):** the authors' own release notes —
  Unofficial Arcanum Patch 2.0.2 (`terra-arcanum.com/drog/uap.html`) and High Resolution Patch 1.5
  (`terra-arcanum.com/drog/highres.html`), by Drog Black Tooth (LEGAL §2). Used only to state what
  the mods *do* for the player; cited, not copied.
- **What is grounded vs inferred after B-063:** the **cluster → subsystem** assignments are now
  grounded by the engine's own log strings referenced from each cluster's functions (see §3–§5, §9),
  so they move to **[G]**. The **per-function specific behaviour** (which changelog line each diffed
  function implements) stays **[I]**: the diffed functions are mostly geometry/compute bodies with no
  own strings, and the stripped binary gives them only `FUN_<addr>` names — the changelog correlation
  is unchanged. Runs that remain unresolvable are kept **[?]** with the reason stated.

## 1. What the exe diff is, and is not
The headline fact from FINDINGS §5 is the **shape** of the diff, and it drives everything below:

- The `.text` changes are **small and clustered**, not spread across the engine: 1940 B over 234
  runs, concentrated in **UI / resolution-layout** address space (`0x53E–0x55E` dense, `0x563–0x57F`)
  plus a thin **startup/config** cluster (`0x401000–0x409000`). This footprint matches a
  **resolution/UI patch** (HighRes) sitting on top of a largely-unchanged engine.
- `.rsrc` roughly quadruples (`0x2798`→`0xCCD0`) — new **UI resources** (HighRes borders, menu
  backgrounds, fonts). `.rdata` size is unchanged.
- The bulk of UAP 2.0.2's content — dialogue/typo corrections, item-description fixes, quest-flag
  fixes, level-cap 100, resistance caps, Stiletto AC/DR bypass, the "use all 8 rotations / disable
  sprite mirroring" change, Race-Mod/beta content, 7 official modules — is **data**, not code. It
  ships in the mod's DAT archives (`ArcanumX*`, `ArcanumZHighRes*`, SA-01) and the `Rules\*.mes`,
  `*.dlg`, `*.pro` files (FINDINGS §4). **The native engine inherits these by reading the installed
  mod data (D-008); they require no engine change beyond correct data loading** (SA-01..SA-04).
- **B-063 refinement:** byte-truth on this box confirms this shape — the diff clusters are now
  grounded as startup/config, UI-layout, render/UI, and (newly identified) a small **turn-based-combat
  /party** cluster (§2, §5). The one correction to the "all data, no code" line above: UAP also ships
  a few turn-based-combat **code** fixes (`0x4B4–0x4B9`); the player-visible effect is still the
  changelog's combat corrections, and rules numbers remain mod data. Level-cap/resistance-cap
  constants were **not** found in the attributable `.data` edits (§9.1), reinforcing they are data.

So the useful split for the impl team:

| Where the change lives | What it is | Engine action |
|---|---|---|
| `.text` runs (this doc) | HighRes resolution/UI geometry + a few startup/config hooks | reproduce as **engine features** (resolution/widescreen D-010, config-driven options) |
| `.data` runs (395) + `.rsrc` growth | patched tables + new UI art | load correct values/art from mod data; see §8 |
| mod DAT / `Rules` mes / dlg / pro | content, balance, bugfixes, rules numbers | **data-driven** — load via SA-01..SA-04, no hardcoding |

## 2. Cluster → subsystem map (B-063: grounded by referenced engine log strings)
The subsystem column is now grounded by the engine's own log/error identifier strings referenced
from the functions in each cluster (read on this box from the Ghidra corpus, facts only):

| Cluster (VA) | Subsystem here | Grounding (B-063 — engine log strings referenced in-cluster) | Conf. |
|---|---|---|---|
| `0x401000–0x409000` | **Startup / config** | `0x401000` references the command-line/config switch names (`scrollfps`, `scrolldist`, `window`, `cheatmode`, `fullscreen`, `doublebuffer`, `nosound`, `no3d`, `mod`, `mpnobcast`, `mpautojoin`, `dialogcheck`, `gendercheck`, `animcatchup`, …) + `Beginning Game` / `Player Start Position` / `Error loading default module` / `Error loading UI module data` | **[G]** |
| `0x53E000–0x55Exxx` (dense) | **Render / HighRes + UI layout** | in-cluster strings: `mainmenu_ui_create_window`, `iso_interface_create`, `intgame_clock_refresh`, `logbk_ui_create`, `gameuilib_init`, `MainMenu_UI`, `Matchmaker_UI`, **`Compact_UI`**, `Slide_UI`, `Had to shorten logbook entry` | **[G]** |
| `0x563000–0x57Fxxx` | **Render / UI (world-map + secondary windows)** | in-cluster strings: `WMapUI__Blit`/`WorldMap`/`townmap`/`WMapUI__Zoomed_Blit`, `redraw_inven_fix_bad_inven`, `schematic_ui_create`, `written_ui_create`, `fate_ui_create`, `intgame_hotkeys`, `Compact_UI` | **[G]** |
| `0x4B4000–0x4B9E00` | **Turn-based combat / party** (was "unclear") | in-cluster strings: `Combat__combat_turn_based_add/begin/subturn/next`, `turn_based`, `auto_attack`, `auto_switch`, `TB_Start`/`TB_End`/`SubTurn`, `Whos_Turn_Set`, `combat_taunts`, `Party__read_table_size` | **[G]** (cluster); per-run behaviour **[?]** |
| `0x4C9xxx` | **Render/UI support helper** | no strings in-cluster; `0x4c9720` is **called from** `0x553370` (UI/layout) + `0x568280`/`0x5684c0`/`0x567e30` (render/UI) | **[I]** (callers grounded) |
| `0x5898xx` | **Module/map loading** (near `.text` end) | the enclosing function `0x589430` references `Can't load module %s` | **[I]** |
| isolated `0x440fc0`/`0x440fe6` | **shared low-level utility** | `0x440fc0` has 12 callers across unrelated subsystems (shared helper); no strings | **[?]** behaviour |
| isolated `0x503ed0` | **unclear** | one caller (`0x441c70`), no strings in either | **[?]** |

Confidence legend used in §3–§9: **[G]** grounded (cluster subsystem confirmed by referenced engine
strings, or run membership confirmed by the Ghidra body table) · **[I]** inferred (grounding is a
caller/neighbour relationship, or a labeled cluster with a specific behaviour that is still a
changelog correlation) · **[?]** unclear (no string/caller grounding, or run falls outside any
Ghidra function body and Ghidra marked no code there).

**Body-coverage fact (B-063):** of the 234 merged `.text` runs (1940 B), **163 runs (1379 B) start
inside a mapped Ghidra function body** and **71 runs (561 B) start outside any body**. The six
outside-body runs ≥ 20 B are `0x57568e` (224), `0x56aadf` (42), `0x563ae2` (39), `0x563c22` (39),
`0x5898e0` (32), `0x54ca1e` (20) — all sit in inter-function padding **inside** the render/UI,
UI-layout or module-load regions above (see §9).

## 3. Render / HighRes resolution & UI layout  — cluster `0x53E–0x55E`, `0x563–0x57F`
This is where the diff is densest, and it lines up with the High Resolution Patch's core job.

**Player-visible behaviour (HighRes 1.5 changelog):**
- The game runs at **arbitrary resolution** (up to 4K+), not the stock 640×480/800×600. **All
  interface elements adapt to the chosen resolution** — the hotbar, AP bar, dialog panes, inventory,
  logbook and world view are re-laid-out per resolution rather than drawn at fixed coordinates.
- UI graphics cleaned up: **top shading removed, full-size borders added** (English/French/German/
  Russian border sets — these are the new `.rsrc`/art, §8).
- **Compact UI** toggled any time with **F10**.
- **Middle-screen menus** can be anchored top / centre / bottom (config option).
- **Splash screens are centred**; **full-screen main-menu backgrounds** (several backdrops).
- Optional **larger dialog/logbook fonts** (remastered size-18 dialog font).

For the port this is already a first-class decision, **not** a patch to replay: the installer's
widescreen question (D-010: yes = 960×600 16:10, no = 800×600 4:3 pillarboxed) and the SA-11 UI
layout spec own the resolution/layout model. This doc only records that the exe runs below are the
HighRes layout/geometry code.

| Function (VA) | Neutral name | Runs · bytes | Behaviour (inferred) | Conf. |
|---|---|---|---|---|
| `0x55366c` | `uiLayoutGeometryMain` | 17 · 354 | largest single-function patch; UI element placement/sizing computed from the active resolution (adaptive layout) | [I] |
| `0x5533c0` | `uiLayoutGeometryB` | 8 · 103 | sibling layout routine (same dense region) | [I] |
| `0x55d060` | `uiPanelPlacement` | 6 · 68 | panel/anchor positioning (e.g. middle-screen menu top/centre/bottom) | [I] |
| `0x546340` | `uiElementRects` | 10 · 37 | many small edits across a large body (2036 B) — per-element rect tweaks | [I] |
| `0x5529c0` | `uiLayoutInit` | 1 · 31 | one run in a large body; layout init/setup | [I] |
| `0x544684` | `uiRectHelperA` | 1 · 17 | small helper (17 B body fully rewritten) | [I] |
| `0x546321` | `uiRectHelperB` | 1 · 15 | small helper (15 B body fully rewritten) | [I] |
| `0x546b40` | `uiPanelDraw` | 1 · 12 | small edit in a 653 B draw body | [I] |
| `0x56fc6b` | `isoViewOrInterfaceDraw` | 2 · 90 | `0x563–0x57F` region; interface/world-view draw geometry | [I] |
| `0x575ca3` | `interfaceDrawB` | 7 · 49 | same region, 750 B body; draw/layout | [I] |

> **B-063 update:** the `0x563–0x57F` cluster is now **grounded as render/UI** (it was only
> adjacency-inferred before). Its functions reference the engine's own UI log strings — `WMapUI__Blit`
> / `WorldMap` / `townmap` / `WMapUI__Zoomed_Blit` (world-map + random-encounter UI, WMapUI/WmapRnd),
> `redraw_inven_fix_bad_inven` (inventory redraw), `schematic_ui_create` / `written_ui_create` /
> `fate_ui_create` (secondary windows), `intgame_hotkeys`, and `Compact_UI`. So the dense diff here is
> the HighRes re-layout reaching the world-map and secondary-window draw/interface code, not just the
> main-screen panels. The two rows above (`0x56fc6b`, `0x575ca3`) therefore move to a grounded cluster
> (subsystem **[G]**); their *specific* per-function behaviour stays **[I]**.
>
> **B-063 reclassification:** four runs that earlier drafts listed as "outside a mapped body" are in
> fact **inside** UI-layout function bodies (three in the largest layout functions, one in a
> non-contiguous fragment) — `0x5535bc` (99 B) ∈ `0x5533c0` (`uiLayoutGeometryB`), `0x5538bf` (81 B) ∈
> `0x55366c` (`uiLayoutGeometryMain`), `0x55d1c6` (72 B) ∈ `0x55d060` (`uiPanelPlacement`), and
> `0x5581b6` (31 B) ∈ `0x5529c0` (`uiLayoutInit`, body fragment `0x5581b6–0x5581d4`). They are
> UI-layout edits (**[G]** cluster membership), not separate unclear runs, and are removed from §9.
> This is why the §2 outside-body ≥ 20 B list has **six** runs (not seven): `0x5581b6` is in-body.

## 4. Startup / config  — cluster `0x401000–0x409000`
**Player-visible behaviour (both mods):**
- **Config-file driven, no command-line prompts** (HighRes 1.5): resolution, **windowed mode**,
  **software renderer**, **double buffer**, **scroll distance** and **scroll FPS** (FINDINGS §8:
  `ScrollFPS 60` / `ScrollDist 30`), preload/broadcast distances, and the DDrawCompat toggle are all
  read at startup from the patch's config instead of command-line switches.
- **Intro logos skipped** (UAP): the Troika and Sierra logo animations no longer play on launch —
  the game goes straight toward the main menu.
- **Faster loading** (UAP): "decreased loading times by optimizing the prototype generation routine"
  — a startup/one-time cost, not a per-frame change.
- **`-window` and `cheatmode`** switches restored/added (UAP) — original Troika debug/windowed paths
  re-enabled.

Port mapping: the port is already windowed/sw-composite by design (D-032), reads its own config, and
the scroll cadence is an SA-12 timing fact (`ScrollFPS/ScrollDist`). The intro-logo skip is a
**behaviour to reproduce** (go to main menu without logo playback) and feeds SA-20 install layout.

| Function (VA) | Neutral name | Runs · bytes | Behaviour (inferred) | Conf. |
|---|---|---|---|---|
| `0x401000` | `startupCmdlineConfig` | 8 · 26 | first `.text` function (1331 B body, non-contiguous); **confirmed** command-line/config parse — references the switch names `scrollfps`/`scrolldist`/`window`/`cheatmode`/`fullscreen`/`doublebuffer`/`nosound`/`no3d`/`mod`/`mpnobcast`/`mpautojoin`/`dialogcheck`/`gendercheck`/`animcatchup` + `Beginning Game` / `Player Start Position` / `Error loading default module` / `Error loading UI module data` | **[G]** |
| `0x4088a2` | `startupConfigA` | 1 · 14 | small startup edit (14 B body) | [I] |
| `0x408733` | `startupConfigB` | 1 · 13 | small startup edit (13 B body) | [I] |
| `0x407335` | `startupConfigC` | 1 · 11 | small startup edit (11 B body) | [I] |

> **B-063 update:** `0x401000` is **grounded [G]** as the command-line/config entry point — its
> referenced strings are exactly the HighRes/UAP config switches named in this section. Which of the
> four startup edits carries the logo-skip vs a specific renderer option vs the prototype-gen
> optimisation is still **not** individually distinguishable (the three small edits carry no own
> strings) → stays [I], residual to B-066. Corroboration in the `.data` census (§9.1): the two
> config-string `.data` runs that UAP changed are precisely `-window` and `-cheatmode` — the two
> switches the changelog says UAP *restored* — while the pre-existing switches are untouched.

## 5. Combat  — a small turn-based-combat cluster *is* identifiable (B-063 correction)
UAP's combat-facing changes the player notices (Stiletto "bypasses AC and DR", creature resistances
**capped at 95%**, weapon-damage adjustments, skill-training-scheme corrections) are **rules numbers
and item/proto data**, served from `Rules\*.mes` and `.pro`/`.dlg` (FINDINGS §4, SA-04) — those
remain **data-driven for the port** (load the mod's values via SA-03/SA-04 and the rules behave
correctly). **[G]** that the *values* live in mod data.

**B-063 correction:** the earlier claim that *no* combat-engine code patch is identifiable is **too
strong**. The previously-"unclear" `0x4B4000–0x4B9E00` cluster is grounded as **turn-based combat /
party** code — its functions reference `Combat__combat_turn_based_add/begin/subturn/next`,
`turn_based`, `auto_attack`, `auto_switch`, `TB_Start`/`TB_End`/`SubTurn`/`Whos_Turn_Set`,
`combat_taunts`, and `Party__read_table_size`. So UAP *does* touch turn-based-combat code: the diffed
runs here are `0x4b4313` (13 B), `0x4b4679`, `0x4b509d`, `0x4b54a4`, `0x4b5572`, `0x4b71bf`,
`0x4b7774`/`0x4b7790` (two runs, 18 B), `0x4b9e02`/`0x4b9e25`/`0x4b9e42` (33 B across a 30 B
non-contiguous body). **[G]** that the *cluster* is turn-based combat/party; **[?]** which specific
behaviour each small run implements (bugfix vs auto-attack/auto-switch tweak vs turn-order fix —
not distinguishable without reading the patched logic, which spec role does not transcribe) →
residual to **B-066**. This does **not** change the port's approach: combat rules/numbers are still
loaded from mod data; the cluster only shows UAP shipped a few turn-based-combat code fixes whose
player-visible effect is the changelog's combat bug/behaviour corrections.

## 6. Rules / balance  — data, not exe constants (B-063 corrects the earlier guess)
- **Level cap 50 → 100** (optional), **removal of the 56-point character-point storage cap**,
  skill-training schemes, spell-cost recalcs — UAP changelog. These are **rule tables / caps**, and
  for the port they are **mod data**: the port reads the installed caps/tables (D-008) and must
  **not** hardcode 50 or 100.
- **Location of the caps — corrected by B-063.** An earlier draft of this section guessed the "bulk"
  of these caps "sit in the 395 `.data` runs". **That claim is superseded:** the B-063 `.data` census
  (§9.1) assigned every one of the 395 runs to a cluster, and **none** of the runs referenced by a
  decompiled function resolves to a combat/rules/spell/item/skill function — the attributable runs are
  UI-layout, render/UI, or the three startup/config strings. **No patched rule-cap constant was found
  in the `.data` diff.** So the caps are **not** in the `.exe` `.data` runs; they live in the mod's
  `Rules\*.mes` (and `.pro`) data, loaded via SA-03/SA-04. Implementers: read caps from mod data —
  do **not** look for them among these `.data` edits.
- **Residual (not an alternative location, just an un-disproven gap):** 208 of the 395 `.data` runs
  are **unreferenced** by any decompiled function within a ±64 B window (base-pointer-indexed static
  tables Ghidra typed only at their base), physically in the `0x5c…` UI-table block. A hidden cap
  constant there cannot be *mathematically* excluded, but the layout/UI character of that block and
  the absence of any rules-function reference point to data, not caps → confirm in **B-066**.

**[G]** that the caps are mod-supplied data (reinforced by the census — the earlier "`.data` runs"
guess is withdrawn); **[?]** only for the un-disproven unreferenced-`.data` residual → B-066.

## 7. Bugfix  — overwhelmingly data / dialogue, not exe code
The majority of UAP 2.0.2 is **text and flag corrections**: proofread dialogue, fixed/missing item
descriptions, quest-progression and flag glitches (e.g. journal recognition, infinite-money loops),
NPC behaviour. These live in the mod's `.dlg` / `.mes` / `.pro` / script data (SA-03, SA-04,
SA-06/07), **not** the `.exe`. The port inherits them by loading the mod data correctly; there is
**no bugfix code run to reproduce** here. **[G]**.

## 8. Multiplayer  — no clearly-MP code run; one engine-render behaviour to note
- **B-063:** no diffed function resolves to the TCP-NET / `tig_net` multiplayer layer (FINDINGS §7).
  The clusters that were unlabeled are now grounded as turn-based-combat/party (`0x4B4–0x4B9`),
  render/UI (`0x563–0x57F`, `0x4C9` helper) and module loading (`0x5898`) — none is netcode. UAP's
  MP-flavoured notes read as data/quest behaviour. Couch co-op is out of scope of the original MP
  anyway (D-012). **[G]** (no MP code run identified).
- **Engine-render note (UAP):** "sprite mirroring is disabled, the game now uses **all 8 rotations**
  for every creature." This is a genuine **engine behaviour** change (stop mirroring 4 directions;
  require 8 real rotations in art). It is **relevant to the renderer**, and SA-02 (`fmt-art.md`)
  already specs 8 rotations with **no** horizontal-mirror synthesis — so the port is already aligned.
  **B-063:** none of the once-unlabeled clusters turned out to be the sprite-rotation path (they are
  combat, UI, and module-load); no `.text`/`.data` run in the diff was found to touch ART rotation
  handling. So "all 8 rotations" is consistent with being **mod art/data-driven** (the mod simply
  ships 8 real rotations and the engine already draws the requested facing), not an isolated code
  patch in this diff. Any residual is in the unreferenced `.data`/`.rsrc` art → B-066. (A6-ref aligned.)

## 9. Runs whose purpose was unclear — B-063 resolution
B-063 re-resolved every run against the Ghidra body table on this box. **Of the original §9 list,
four are now re-classified as in-body UI-layout edits** (moved to §3), the **four cluster labels
are grounded** (§2), and the **outside-body runs are kept [?] but now have a confirmed region and
bounds**. Facts only — Ghidra marked no code at the outside-body gaps, so their behaviour is not
transcribable (and spec role would not transcribe patched logic regardless).

| Run (VA) | Bytes | B-063 finding (body table + region) | Region (grounded) | Conf. |
|---|---|---|---|---|
| `0x57568e` | **224** | **single largest run; confirmed outside any body** — sits in the inter-function gap `0x575574…0x575770` (prev fn `0x5754c0` ends `0x575574`; next fn starts `0x575770`); fills most of a 508 B gap | **render/UI `0x575` (world-map UI area)** — candidate injected UAP code / code cave | [?] behaviour |
| `0x56aadf` | 42 | outside body; gap after fn `0x56a990`, before `0x56afd0` (which refs `Found something other than a handle`) | render/UI `0x563–0x57F` | [?] behaviour |
| `0x563ae2` | 39 | outside body; gap after fn `0x563790`, before `0x563b10` | render/UI `0x563–0x57F` | [?] behaviour |
| `0x563c22` | 39 | outside body; gap after fn `0x563b10` | render/UI `0x563–0x57F` | [?] behaviour |
| `0x5898e0` | 32 | outside body; gap after fn `0x589430` (refs `Can't load module %s`), before `0x589a20` | module/map loading `0x5898` | [?] behaviour |
| `0x4b9e02`+`0x4b9e25`+`0x4b9e42` | 33 | **in-body** — own fn `0x4b9e02` (30 B, non-contiguous, fully touched) | **turn-based combat/party `0x4B4–0x4B9`** | [G] cluster / [?] run |
| `0x4b7790` (+`0x4b777b`) | 18 | **in-body** — own fn `0x4b7790` (170 B) | **turn-based combat/party** | [G] cluster / [?] run |
| `0x4b4313` | 13 | **in-body** — own fn `0x4b4313` (12 B, fully rewritten) | **turn-based combat/party** | [G] cluster / [?] run |
| `0x4c9720` | 20 (7 runs) | **in-body** — own fn `0x4c9720` (225 B); **called from** `0x553370` (UI/layout) + `0x568280`/`0x5684c0`/`0x567e30` (render/UI) | **render/UI support helper `0x4C9`** | [I] (callers) / [?] run |
| `0x440fde` + `0x440fe6` | 37 + 29 | **in-body** across two adjacent tiny fns `0x440fc0` (ends `0x440fe5`) and `0x440fe6`; `0x440fc0` has **12 callers across unrelated subsystems** | shared low-level utility | [?] behaviour |
| `0x503ed0` | 18 | **in-body** — own fn `0x503ed0` (70 B); one caller `0x441c70`; no strings | unclear | [?] |

> **Removed from the unclear list (now §3, in-body UI-layout):** `0x5535bc` (99 B) ∈ `0x5533c0`,
> `0x5538bf` (81 B) ∈ `0x55366c`, `0x55d1c6` (72 B) ∈ `0x55d060`, and `0x5581b6` (31 B) ∈ `0x5529c0`
> (`uiLayoutInit`, non-contiguous body fragment `0x5581b6–0x5581d4`). The §9.0 "87 of 292 raw runs
> start outside a function body" figure resolves, on the **merged** 234-run list, to **71 runs
> (561 B) outside any body vs 163 runs (1379 B) inside** — i.e. ~71 % of the changed bytes land in
> mapped function bodies. The outside-body runs ≥ 20 B are exactly the six in the table above
> (`0x57568e`, `0x56aadf`, `0x563ae2`, `0x563c22`, `0x5898e0`, `0x54ca1e`); `0x5581b6` is **not** among
> them (it is in-body, per the reclassification above).

### 9.1 `.data` census (395 runs / 1001 B) — B-063
Censused on this box by resolving each `.data` run against the corpus symbol map and assigning every
run to **exactly one** category (its dominant referencing-function cluster, or "unreferenced").
Categories are **disjoint and sum to the full 395 runs / 1001 B** (verified against
`gamedata/rea/pe-notes.txt` + the Ghidra corpus):

| Category | Runs | Bytes | Evidence |
|---|---|---|---|
| **Startup/config** (ref'd by `0x401`/`0x404` fns) | 3 | 39 | the **two command-line switch-string edits** `0x59a125` (8 B, the `-window` entry) + `0x59a199` (9 B, the `-cheatmode` entry) — exactly the two switches UAP's changelog says it *restored*; **plus the UAP identity string** `0x59bc6c` (22 B, `Unofficial Patch 2.0.2`, shown by the version/about fn `0x4045d0`). These three are the *only* `.data` runs referenced from the startup/config cluster |
| **UI-layout constant tables** (ref'd by `0x53E–0x55E` fns) | 168 | 395 | referenced by the UI-layout functions incl. `0x546340` (`uiElementRects`, refs `MainMenu`); regularly-strided record edits (e.g. 6 B at `0x30` stride) = per-element rect/coord/anchor tables in the `0x5c…` block |
| **Render/UI tables** (ref'd by `0x563–0x57F` fns) | 8 | 47 | referenced by render/UI functions; **includes** the hotkey table `0x5cb4bc` (37 B, ref'd by `0x57d840`/`0x57e460`, `hotkey`) + 7 smaller runs (10 B) |
| **Other-cluster isolated** (ref'd by misc fns) | 8 | 84 | one run each referenced from an unrelated cluster (`0x468`, `0x4b0`, `0x4ce`, `0x4d5`, `0x51b`, `0x560`, `0x562`, `0x588`; the `0x588` run is 62 B) |
| **Unreferenced static tables** | 208 | 436 | no decompiled function references an address within ±64 B; base-pointer-indexed static arrays physically inside the same `0x5c…` UI-table block (Ghidra typed only the table base) |
| **Total** | **395** | **1001** | reconciles with FINDINGS §5 |

(Categories are mutually exclusive — the switch-string and identity-string runs are counted **once**,
inside "Startup/config"; the hotkey table is counted **once**, inside "Render/UI tables".)

**Census takeaway:** the attributable `.data` edits are overwhelmingly **UI-layout constant tables**
(element rects/coords/anchors — the data half of the HighRes re-layout, 168 runs / 395 B) plus a
little render/UI table data, with the startup/config cluster accounting only for the two restored
switch strings and the UAP identity string. **No attributable `.data` run is referenced by a
combat/rules/spell/item/skill function** — supporting §6 that caps/rules are mod data, not `.exe`
constants. The 208 unreferenced runs are a residual (→ B-066) but lie in the UI-table block.

**`.rdata`:** FINDINGS §5 notes the section *size* is unchanged; the byte-diff shows **2 small runs /
15 B** differ (`0x596004` 13 B, `0x596019` 2 B) at the very start of `.rdata`, not referenced by any
symbol — candidate build/compiler stamp, not code. Minor; not behaviour-relevant.

**`.rsrc` (0x2798→0xCCD0):** new HighRes UI resources (borders, menu backgrounds, fonts) + new UAP
resources; the port supplies the equivalent via the installed mod art, not via `.rsrc`. A per-resource
census is deferred (not behaviour-relevant to the engine) → B-066.

## 10. Implementer acceptance tests (synthetic fixtures — no game data)
These assert the **behaviours** above using fixtures the impl team builds by hand. None needs the
game DATs or the mod exe. They verify the port *reproduces the mod behaviour*, not the byte-patch.

**T-UAP-1 — resolution-adaptive UI layout (HighRes §3, SA-11).**
Feed the layout/geometry module two resolutions: `960×600` (widescreen=yes) and `800×600`
(widescreen=no, pillarboxed). Assert each UI element's computed rect is inside the surface and scales
with resolution (e.g. the AP/quick-slot bar spans the bottom at both sizes; dialog pane centred).
Assert **no** element is drawn at a hardcoded 640×480/800×600 offset. (Fixture: a tiny element table
with relative anchors; compare computed rects at both sizes.)

**T-UAP-2 — config-driven options, no command line (HighRes §Config, §4).**
Build a synthetic config buffer setting `widescreen`, `windowed`, `software renderer`,
`double buffer`, `ScrollFPS=60`, `ScrollDist=30`, menu-anchor = centre. Assert the engine reads each
from config and that each toggle changes **only** its own setting (mirror the installer's
one-flag-one-effect test, D-041). No command-line switch is required for any of them.

**T-UAP-3 — intro logos skipped (UAP §4).**
With a config/flag equivalent to "skip intro", assert the startup state machine transitions
launch → main menu **without** entering any logo/FMV playback state. (Fixture: a stubbed scene graph;
assert the logo scene is never pushed.)

**T-UAP-4 — compact UI toggle (HighRes F10).**
Assert an F10 action toggles between full and compact UI layouts and that element rects differ
between the two modes but both stay on-surface. (Fixture: two layout presets + the toggle action.)

**T-UAP-5 — 8 rotations, no mirroring (UAP §8, SA-02).**
Build a synthetic 8-direction critter art fixture (SA-02 T-ART-3) and assert the render path requests
a per-facing rotation index `0..7` and **never** horizontally mirrors a sprite to synthesise a
missing direction. (Guards the "all 8 rotations / mirroring disabled" behaviour.)

**T-UAP-6 — rules come from data, not hardcoded (UAP §5/§6).**
Build a synthetic `Rules`-style MES fixture (SA-03) carrying level-cap=100 and a resistance-cap=95
entry. Assert the rules layer reads the cap from the fixture and that changing the fixture to cap=50
changes behaviour — i.e. no literal `50`/`100`/`95` is baked into the engine.

## 11. VIM1S lean impl notes (per `docs/plan/perf-budget.md`, D-031..D-036)
- **Resolution-adaptive layout is compute-once, not per-frame.** Recompute UI element rects only on
  resolution/UI-mode change (startup, window resize, F10), cache the rect table, and reuse it every
  frame. On the in-order A35 this keeps the per-frame cost to the one 960×600 software composite +
  single upload already budgeted (D-032); no per-frame geometry math.
- **Config is read once at startup** — integer fields only (scroll fps/dist, anchors, toggles); no
  per-frame parsing. Matches the ≤5 s cold-start target.
- **New HighRes UI art** (borders, backgrounds, fonts) flows through the normal ART path (SA-02) and
  the decoded-art LRU (D-034/D-047) — borders/backgrounds are a handful of large-ish frames: keep
  them pinned while the matching screen is up, release on transition (`arc_cache_trim`).
- **8 rotations vs mirroring:** 8 real rotations means more distinct frames resident than a
  mirror-4 engine, but SA-02 §8 already says cache only the facing(s) in use, not all 8 — so the RSS
  budget is unaffected if eviction stays per-facing.

## 12. Spikes / open items
| ID | Status / Unknown | Method / outcome |
|---|---|---|
| **B-063** | **DONE (this box, 2026-10-30).** Clusters grounded by referenced engine log strings; §9 unclear runs resolved (region + body-membership); 395 `.data` runs censused (§9.1). The 224 B `0x57568e` and the other outside-body gap runs are confirmed to start outside any Ghidra body (behaviour not transcribable), now with region + bounds. | On the box (LEGAL §3-4): re-resolved the diff against the Ghidra `decompile-all` body table + read function cross-references for facts only (entries, body ranges, call edges, referenced engine strings). No pseudo-code copied. |
| **B-066** | **Residual follow-ups** (box/Mac): (a) per-run *behaviour* of the small turn-based-combat runs (`0x4B4–0x4B9`) and of the shared utility `0x440fc0`; (b) what the outside-body gap runs (esp. `0x57568e` 224 B) actually do, if Ghidra can be coaxed to mark code there; (c) the 208 unreferenced `.data` runs (confirm none is a rule cap); (d) `.rsrc` per-resource census. All non-blocking. | Deeper per-function RE / targeted Ghidra disassembly at the gap VAs; facts → this doc. |
| A6-ref | "all 8 rotations / no mirroring": **confirmed** no `.text`/`.data` run in the diff touches ART rotation; behaviour is mod art/data-driven, already aligned in SA-02 `fmt-art.md`. | Cross-checked during B-063. |

## 13. Decision recorded
**D-052** — the native port reproduces UAP 2.0.2 + HighRes 1.5 **behaviour from the installed mod
data + the port's own config** (resolution/widescreen is a first-class engine feature, D-010), and
does **not** replay the Windows exe byte-patches. This doc is a behaviour reference only. The bulk of
UAP (content, dialogue, item, rules, balance, bugfix) is mod **data** and is inherited by correct
data loading (SA-01..SA-04), not by any engine code change.

**D-055** — B-063 byte-truth (this box) **confirms the shape of D-052** and refines it:
- The `.text` diff clusters are now **grounded** (not inferred) by the engine's own log strings:
  startup/config (`0x401`), UI-layout (`0x53E–0x55E`), render/UI world-map + secondary windows
  (`0x563–0x57F`), and a small **turn-based-combat/party** cluster (`0x4B4–0x4B9`). The `.data` edits
  are overwhelmingly **UI-layout constant tables** + config switch strings + the UAP identity string.
- Two refinements to D-052's wording: (1) UAP *does* ship a handful of turn-based-combat **code**
  fixes (§5) — it is not true that "no combat code patch is identifiable"; the player-visible effect
  is still the changelog's combat bug/behaviour corrections, and the port's rules stay data-driven.
  (2) No patched rule-cap constant was found in the attributable `.data` runs, **reinforcing** that
  caps/level/resistance numbers are mod data (§6), not `.exe` constants.
- What stays open (**B-066**, non-blocking): the per-run behaviour of the small combat/utility runs,
  the contents of the outside-body gap runs (esp. the 224 B `0x57568e` code cave — confirmed to start
  outside any Ghidra body), the 208 unreferenced `.data` runs, and a `.rsrc` per-resource census.
- Role: spec. Facts only; no decompiler pseudo-code copied, no bytes quoted beyond offsets/sizes;
  REA output stays gitignored (LEGAL §3-4). · (Numbered **D-055** per the ID reserved for this task.)
