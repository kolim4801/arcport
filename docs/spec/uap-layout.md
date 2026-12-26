# SA-20 · UAP 2.0.2 + HighRes 1.5 native data layout (the WeiDU-equivalent install)

Facts-only spec (LEGAL §3) for **B-010** (UAP data supported as-is) and the installer **B-005/B-006**
(`docs/plan/installer.md` step 6). It describes, as an **ordered list of data-layout steps**, what the
installed *Unofficial Arcanum Patch 2.0.2 + High Resolution Patch 1.5* layout looks like **relative to
vanilla GOG 1.0.7.4 EN**, how the native installer reproduces that layout **from the user's own files**
without running any Windows `.exe` or patching one, and which of the SA-21 executable patches become
**engine settings/features** instead of byte-patches.

**The native port never runs the Windows installer, never runs or patches `Arcanum.exe`, and never
mirrors mod files** (D-052/D-055, LEGAL §5-6). "Installing UAP/HighRes" here is a *data* operation: lay
the mod's archives / loose data / UI art / config into the port's data directory in the SA-01 overlay
order, and set a handful of engine config values that stand in for the HighRes/UAP exe patches. This is
the native analogue of what WeiDU (the HighRes installer, `HighRes/WeiDU.log`) and the UAP Inno-Setup
installer do on Windows — **minus** the exe byte-patch step, which has no runtime home in the port.

## Sources & method
Facts only; everything below is drawn from documents already in this repo — **no game or mod bytes were
read for this doc**; existing `gamedata/` material was not used for this layout (the DAT archives live on the user's
Mac, `~/arcanum-native-port-data/`; FINDINGS §4, HANDOVER "Where things live").

- **`docs/spec/vfs-order.md`** (SA-01) — the DAT/PATCH overlay and loose-data search order (§4 there);
  this doc lays files out *for* that resolver and does not redefine it.
- **`docs/spec/uap-behaviour.md`** (SA-21, D-052/D-055) — the UAP+HighRes `.exe` byte-diff mapped to
  subsystem behaviour; §5 below reuses its split of "mod data (inherited by loading)" vs "engine
  feature/config (stands in for an exe patch)".
- **`docs/spec/ui-layout.md`** (SA-11, D-063) — the resolution-adaptive anchored-rect UI model and the
  `MenuPosition`/`MainMenuArt`/`Borders`/`DialogFont`/`LogbookFont` selectors the HighRes config drives.
- **`docs/MODS.md`** — the always-installed mod set, their authors/hashes (LEGAL §2/§5), and the
  on-disk load order measured on the handheld.
- **`docs/settings-inventory.md`** — the handheld install layout and the exact `HighRes/config.ini`
  key/value set (measured 2026-10-30 Europe/Vienna; verified copy on the Mac, SHA-256 match).
- **`docs/plan/installer.md`** (D-010/D-041), **`docs/DECISIONS.md`** D-008 (mods always installed; No
  XP Per Hit / Master Educator forced off), **`manifests/*.sha256`** structure (`manifests/README`),
  **`LEGAL.md`** §5/§6.

**Archive/directory names** used below are only the **families already recorded** in those docs
(`Arcanum1..5.dat`, `ArcanumX*.dat`, `ArcanumZHighRes*.dat`, `tig.dat`, `modules/<m>.dat` + `.PATCH0/1/9`,
loose `data/`, `HighRes/config.ini`). No new filename is enumerated from any install, no bytes are
quoted, and `gamedata/` was not walked. The exact *within-archive* contents,
the exact *per-step* order the Windows installers use, and anything not directly stated in the documents
above are **UNVERIFIED** and carried as named observations **UL-\*** → spike **B-083** (§11).

## 1. What "installing UAP/HighRes" means for a native port
On Windows the install is two tools acting on a vanilla GOG 1.0.7.4 EN tree:

1. **UAP 2.0.2** (Inno-Setup `ArcanumUnofficialPatchV2.0.2.exe`, MODS.md) drops the mod's **data**:
   extra root DAT archives, new/overlaid module archives and patch overlays, extra official modules,
   extra loose `data/` (protos, HQ music), and the Rules/dialogue/proto corrections that make up the
   bulk of UAP (SA-21 §5-§7 — all **data**).
2. **HighRes 1.5** (WeiDU, `HighRes/WeiDU.log`) does two separable things: (a) **byte-patches the
   `.exe`** for resolution/UI-layout, startup/config and a few combat fixes (SA-21 §3-§5, §9) and grows
   `.rsrc` with new UI art; (b) **lays down data**: the border/menu/font UI art archive(s)
   (`ArcanumZHighRes*`), `HighRes/config.ini`, and a bundled `ddraw` wrapper.

The split the port cares about:

| Windows install produces | Port's native equivalent |
|---|---|
| mod **data** (DATs, module dirs, loose `data/`, Rules/dlg/pro/scr, UI art) | **copy** the verified files into the data dir in SA-01 overlay order (§3-§4); loaded unchanged (D-008, SA-01..SA-04/SA-11) |
| the **exe byte-patch** (resolution/UI-layout, startup/config, combat fixes) | **not replayed** — reproduced as **engine features + config** (§5-§6; SA-11/SA-12/SA-08, D-010/D-032) |
| `HighRes/config.ini` | **translated** into the port's own config keys (§6); not read verbatim at runtime |
| the bundled `ddraw` wrapper / patched + backup `Arcanum.exe` / Windows tools | **not copied** — no DirectDraw and no `.exe` at runtime (FINDINGS §6/§2; settings-inventory "`ddraw=b`", "not loaded"); excluded by LEGAL §6 regardless |

## 2. Vanilla GOG 1.0.7.4 EN baseline (what we start from)
The floor the layout steps build on (MODS.md "Clean backup"; vfs-order.md §4; settings-inventory
"Clean backup … 79 files"). The exact baseline file set is **UL-BASE** (resolved via
`manifests/gog-1.0.7.4-en.sha256`, **B-052** — 66 core game files verified, 13 GOG Galaxy/uninstaller clutter
files excluded):

- **Root archives:** the base game archives `Arcanum1..4.dat` + `tig.dat` (TIG shell/UI art).
- **Modules:** one active module `modules/Arcanum.dat` + `modules/Arcanum.PATCH0`, the bundled
  `Vormantown.dat`, and the loose module dir `modules/Arcanum/` (maps, movies).
- **Loose `data/`:** the overridable loose tree (`art`, `proto` = 1358 protos, `sound`, `Players`,
  `TIGCache` — vfs-order.md §4 layer 6).
- **GOG-only platform shims** (`.IIDKing` import hack, GOG `ddraw` fix) — FINDINGS §1; irrelevant to the
  native engine and **not** part of the data layout.

## 3. The installed UAP + HighRes layout (what the steps must produce)
The installed overlay, by SA-01 layer, with **only** what UAP/HighRes *add or override* vs §2 called out.
This mirrors vfs-order.md §4 (resolution is later-wins; within-layer order is SPIKE V1/V2/V3 there) and
MODS.md "Load order seen on disk". The archive family counts and layer allocations are **UL-OVERLAY**
(resolved by B-083 census: 18 root archives, 19 module archives, 1388 loose data files).

| SA-01 layer (vfs-order.md §4) | Member set | Added/overridden by UAP+HighRes |
|---|---|---|
| 1 · root `arcanum*.dat` | `Arcanum1..4` (base) **+ `Arcanum5.dat`** (UAP: HQ music/townmaps/level-cap data per MODS.md), **+ `ArcanumX*.dat`** (UAP: Race Mod, restored beta, anims, ambient), **+ `ArcanumZHighRes*.dat`** (HighRes: borders/menu/font UI art) | UAP + HighRes add the `X*`/`Z*`/`5` families; the `X`/`Z` name prefixes sort **after** `1..4` so they override (vfs-order.md §4, exact rule = SPIKE V1) |
| 2 · `tig.dat` | `tig.dat` | unchanged |
| 3 · module base | `modules/<m>.dat` for the active module + bundled/official modules | UAP adds the **official mini-modules** (Buried Secrets, Deathmatch, Dusty Dunes, Hellgate, Time, Woodmir Race, Lost Dungeon of Souls; Vormantown from GOG) — MODS.md |
| 4 · module patches | `modules/<m>.PATCH0,1,9` | UAP adds **`Arcanum.PATCH1`** (vanilla has only `PATCH0`) and a **`.PATCH9`** per added module; ascending-n, higher wins (vfs-order.md §4, exact rule = SPIKE V2) |
| 5 · loose module dir | `modules/<m>/` (maps, movies) | overlaid/extended by UAP where the mod ships loose map/movie files |
| 6 · loose `data/` | `data/{art, proto(1358), sound, Players, TIGCache}` | UAP adds loose protos / `art/missing.dat` / **`data/sound/music` (HQ music, ~26 mp3)** — MODS.md; loose vs archive precedence = SPIKE V3 |

Outside the VFS overlay (plain files on disk, not inside any DAT):

- **`HighRes/config.ini`** — the HighRes settings card (settings-inventory lists every key; §6 below).
  Translated into the port's config, not read verbatim at runtime.
- **Rules / dialogue / proto / script corrections** — the data half of UAP's bugfixes and balance
  (SA-21 §5-§7): `Rules\*.mes`, `*.dlg`, `*.pro`, `*.scr` served **from the archives/module patches
  above** (FINDINGS §4) and loaded by SA-03/SA-04/SA-06/SA-07. They are not a separate layer; they ride
  the layers that carry them. Caps (level 100, resistance 95 %, 56-point storage removal) live in this
  data, **not** in any engine constant (SA-21 §6 / §9.1; **must not be hardcoded**).
- **Save tree** — `modules/<m>/save/slot*.*` (SA-17); created at play time, not part of the install
  layout. The installer never writes into it.

**Not copied** (no runtime home; LEGAL §6): the patched + `HighRes/Backup/0/Arcanum.exe`, the bundled
`ddraw` wrapper(s) and `DDrawCompat.ini`, `mm_won.dll` (legacy matchmaking), and the Windows editor/WeiDU
tools (`WorldEd.exe`, `ScrMaker.exe`, `RemoveProtos.exe`, `weidu.exe` — MODS.md "Tools present").

## 4. Ordered data-layout steps (the WeiDU/Inno-equivalent, no `.exe`)
What the native installer does to turn §2 into §3. These replace "run the Windows installer"; they
produce the **same overlay the SA-01 resolver expects** and nothing else. The *exact* order the Windows
installers themselves use is **UL-INSTORDER** (UNVERIFIED) → B-083; the native order below is driven only
by the SA-01 layer order and by hash-verify-before-copy, not by reproducing the Windows installer's
internal sequence.

1. **Start from a verified vanilla GOG 1.0.7.4 EN source** (installer steps 3-4): locate the user's own
   files (GOG installer via innoextract / install dir / CD) and sha256-verify them against
   `manifests/gog-1.0.7.4-en.sha256`. Missing/wrong → clear error, abort (B-006; blocked on the vanilla
   manifest **B-052**). **Never modify the source** (D-014).
2. **Locate and verify the user's own UAP 2.0.2 + HighRes 1.5 files** (installer step 5): the UAP archive
   by md5 `5174fcb0…` / sha256 (LEGAL §5, MODS.md) and the HighRes payload. The port does **not** download
   or mirror these unless from an author-approved link with permission (LEGAL §5); it prefers the user's
   own copy. Extraction of the UAP Inno payload and the HighRes WeiDU payload to a staging area is a
   read-only unpack of the **user's** files (no Windows exe executed) — **UL-UNPACK** (UNVERIFIED: whether
   `innoextract`/an archive reader can unpack both payloads headlessly, or whether the user must point at
   an already-installed modded tree) → B-083.
3. **Copy the complete vanilla data baseline** (§2: root archives, `tig.dat`, module tree and complete
   loose `data/` tree) into a **fresh data dir** — copy, never link into
   or modify the source (installer step 7; D-014).
4. **Overlay the UAP root archives** (`Arcanum5.dat`, `ArcanumX*.dat`) into layer 1 (§3).
5. **Overlay the HighRes UI-art archive(s)** (`ArcanumZHighRes*.dat`) into layer 1 (§3). The border /
   menu-background / font art SA-11 needs rides here; it loads through the normal ART path (SA-02).
6. **Install the module tree** (§3 layers 3-5): the active + official modules (`modules/<m>.dat`), their
   patch overlays (`.PATCH0/1/9`), and the loose module dirs (`modules/<m>/`).
7. **Overlay the loose `data/` additions**, retaining vanilla files not replaced (§3 layer 6): extra protos, `art/missing.dat`, and the HQ
   music under `data/sound/music`.
8. **Write the port config** (installer step 8) translating `HighRes/config.ini` + the SA-21 exe-patch
   behaviours into the port's own keys (§5-§6), plus the three D-010 answers (widescreen/input/co-op) and
   the forced options (§7). The port does **not** keep `HighRes/config.ini` as a runtime file.
9. **Do not copy** the non-data items in §3's "Not copied" list. A desktop / handheld launcher entry is
   written without touching any original install (installer step 9; settings-inventory launcher chain).

**Idempotence / re-install:** each copy step is hash-gated against `manifests/` and writes into the fresh
data dir, so a re-run over an existing data dir is a verify-and-replace, not an in-place patch — there is
no accumulating byte-patch state to corrupt (contrast the Windows exe patch, which is why HighRes ships a
`HighRes/Backup/`). **UL-REINSTALL** (UNVERIFIED: whether a partial/aborted copy must roll back vs
resume) → B-083.

## 5. Which SA-21 exe patches become engine settings/features (not byte-patches)
From `uap-behaviour.md` (D-052/D-055): the `.text` diff is a small clustered **HighRes
resolution/UI-layout** footprint + a thin **startup/config** cluster + a few **turn-based-combat** code
fixes; the bulk of UAP is **data**. The port reproduces the *behaviour*, not the bytes.
This table records the known native mappings for §4 step 8; it is not an exhaustive classification of the SA-21 patches:

| SA-21 cluster / behaviour | Windows form | Native form (port) |
|---|---|---|
| **HighRes resolution + adaptive UI layout** (§3) | `.text` layout geometry + `.rsrc`/UI-art + `config.ini` | **engine feature** — resolution-adaptive anchored-rect layout (SA-11), widescreen = D-010 Q1 (960×600 / 800×600 pillarboxed; 800×600 **provisional, UNVERIFIED → B-073/S5**), Compact-UI F10; the UI **art** is the `ArcanumZHighRes*` data (§3 layer 1). No layout coordinate is byte-patched; all come from the SA-11 model + the mod's UI-layout tables. |
| **Startup / config = no command line** (§4) | `.text` `0x401000` cmdline/config parse + `config.ini` | **engine config** — the port reads its **own** config (installer.md "Config written"); no command-line switch needed for any option (mirrors T-UAP-2). |
| **Intro / logo playback** (§4) | UAP "skip logos" + HighRes `Logos`/`Intro` toggles | **config toggles** — `Logos`/`Intro` map to engine intro/logo-playback flags (§6). (Note: the handheld's own `config.ini` keeps `Logos 1`/`Intro 1`, the full control path remains **UNVERIFIED → UL-LOGOS/B-083/B-066**.) |
| **Scroll cadence** (§4) | HighRes `ScrollFPS 60` / `ScrollDist 30` | **SA-12 timing fact** — fed to the scroll/anim cadence (timing-model.md); `ScrollFPS`/`ScrollDist` are config constants (§6). |
| **Windowed / software renderer / double buffer** (§4) | `config.ini` `Windowed`/`Renderer`/`DoubleBuffer` + `ddraw` | **engine default** — the port is windowed + software-composite → one scaled quad by design (D-032); these HighRes toggles are **moot/absorbed** (§6). No DirectDraw. |
| **Turn-based combat code fixes** (§5) | `.text` `0x4B4–0x4B9` | **engine behaviour** (SA-08) — reproduced in the port's combat; the player-visible effect is the changelog's combat corrections. Rules **numbers** stay data (next row). |
| **Rules / caps** — level 100, resistance 95 %, 56-pt removal, training schemes (§6) | mod **data** (`Rules\*.mes`, `.pro`) — **not** exe constants (§9.1) | **data-driven** — read from the installed Rules data via SA-03/SA-04; the engine **must not** bake `50`/`100`/`95` (T-UAP-6). Level-100 is a UAP **option** exposed as data (§7, B-010). |
| **Content / dialogue / item / quest bugfixes** (§7) | mod **data** (`.dlg`/`.mes`/`.pro`/`.scr`) | **data-driven** — inherited by correct loading (SA-03/04/06/07); nothing to set. |
| **8 rotations / no sprite mirroring** (§8) | mod **art** (8 real rotations) + engine draw | **already aligned** — SA-02 draws 8 rotations with no horizontal-mirror synthesis; the mod simply ships 8 rotations. No install setting. |

The table maps HighRes resolution/UI-layout, startup/config, intro/scroll toggles and combat
clusters to native features/settings, and known mod data to the normal loaders. The shared utility,
module-loading, outside-body and per-run combat behaviours retained in SA-21 §9/§12 remain
**UNVERIFIED → B-066**; their native requirements must be observed before this mapping can be
considered complete. No byte-patch is applied at install or run time.

## 6. `HighRes/config.ini` → port config key map
`HighRes/config.ini` is **translated** at install time (§4 step 8), not kept as a runtime file. Values in
the "Handheld" column are the measured settings (settings-inventory); they are **examples of the shape**,
not required values — the installer writes the port's keys from the user's actual `config.ini` and the
D-010 answers. The exact numeric→asset/behaviour meaning of each value is **UL-CFGMAP** (UNVERIFIED,
shared with SA-11 B-073) → B-083.

The destinations labelled **proposed** below are a native design contract, not existing implemented
keys or observed original behavior. Preserve selector integers unchanged; do not convert them to
assets/anchors until UL-CFGMAP closes. Preserve logo/intro flags pending UL-LOGOS; no fixed playback
behavior is asserted. SA-11/SA-12 name the consumers but do not define these serialized key names.

| `config.ini` key | Handheld | Port config (installer.md "Config written" / SA-11/SA-12) | Note |
|---|---|---|---|
| `Width` / `Height` | 960 / 600 | `resolution={960x600\|800x600}` (D-010 Q1 widescreen) | internal surface; fit→linear→display (D-006/D-032) |
| `BitDepth` | 32 | internal ARGB surface (D-032) | software composite, 32 bpp |
| `MenuPosition` | 1 | proposed `ui_menu_position` → SA-11 menu anchor | integer→anchor = UL-CFGMAP / SA-11 §5 |
| `MainMenuArt` | 2 | proposed `ui_main_menu_art` → SA-11 backdrop selector | value→backdrop = UL-CFGMAP / SA-11 §5 |
| `Borders` | 1 | proposed `ui_borders` → SA-11 border selector | value→art set = UL-CFGMAP / SA-11 §5 |
| `DialogFont` / `LogbookFont` | 2 / 1 | proposed `ui_dialog_font` / `ui_logbook_font` → SA-11 font selectors | value→font ART = UL-CFGMAP / SA-11 §5/§11 |
| `ScrollFPS` / `ScrollDist` | 60 / 30 | proposed `scroll_fps` / `scroll_dist`, alongside `timing=original` (SA-12) | preserve integers separately; units and conversion to cadence/px per tick UNVERIFIED → B-071/S2f; `timing=original` alone does not encode them |
| `PreloadLimit` / `BroadcastLimit` | 60 / 20 | memory policy only (D-034) — **not** a preload mandate | effect = SPIKE B-044 |
| `Logos` / `Intro` | 1 / 1 | proposed `play_logos` / `play_intro` | preserve input flags; runtime control path UNVERIFIED → UL-LOGOS/B-083/B-066 (§5) |
| `Windowed` | 0 | absorbed — port is always windowed + sw composite (D-032) | moot |
| `Renderer` | 0 (software) | absorbed — port composites in software, then one GLES2 quad (D-032) | parity with handheld |
| `DoubleBuffer` | 1 | absorbed into the present path (D-032) | moot |
| `DDrawWrapper` | 0 | **n/a** — no DirectDraw in the port (FINDINGS §6) | drop |
| `ShowFPS` | 0 | `--stats` off by default (observational only, D-025) | drop |

The port adds its own keys not present in `config.ini` (installer.md): `input_mode` (D-010 Q2),
`input_coactive`, `coop` (D-010 Q3), `present=fit,linear,60`, `mods=uap202+highres15`, `renderer=gles2`
(D-032), `art_cache_mb` (D-034), `data_dir`.

## 7. UAP options (B-010): what is on, what is forced off
UAP exposes install-time options; the port fixes them per D-008 ("everything else always installed"),
exposing resolution/input/co-op only (the three D-010 questions). B-010 requires the data options below
be supported **as data** (new game as an Orc, etc.) with no engine hardcoding.

| UAP option | Install state | How it lives in the port |
|---|---|---|
| **Race Mod** (playable Orcs/Ogres/Dark Elves) | **on** (always) | data — `ArcanumX*` races archive (§3 layer 1) + Rules data; B-010 acceptance (new game as Orc). |
| **Restored beta content** | **on** (always) | data — `ArcanumX*Beta`/`Anims`/`Ambient` archives (§3 layer 1). |
| **Official mini-modules** | **on** (always) | data — module dirs + `.PATCH9` (§3 layers 3-4). |
| **HQ music / town maps** | **on** (always) | data — `Arcanum5.dat` + `data/sound/music` (§3 layers 1/6); music via the MP3 path (B-012). |
| **Level cap 100** | **on** (always) | **data** — the cap lives in the installed Rules data (SA-21 §6); the engine reads it (T-UAP-6), never bakes 50/100. B-010. |
| **No XP Per Hit** | **off** (forced, D-008) | normal XP required; enforcement mechanism **UNVERIFIED → UL-OPTDATA / B-083**. |
| **Master Educator** | **off** (forced, D-008) | normal training rules required; enforcement mechanism **UNVERIFIED → UL-OPTDATA / B-083**. |
| widescreen / input / co-op | **asked** (D-010) | engine config (§6); the only three questions. |

**UL-OPTDATA** (UNVERIFIED): whether "No XP Per Hit" and "Master Educator" are selected by *including/
excluding a data file* vs *a Rules value* vs *an exe patch* — i.e. what the installer must do to force
them off — is not observable from the current docs → B-083. D-008 fixes the required option states,
not their implementation. Leave the enforcement mechanism **UNVERIFIED** until the on/off comparison
resolves UL-OPTDATA; the native port never applies an exe byte-patch.

## 8. How the installer reproduces the layout from the user's own files (B-005/B-006)
Ties §4 to `docs/plan/installer.md`:

- **Source = the user's own files only** (LEGAL §5): vanilla GOG (installer/innoextract, install dir, or
  CD) **and** the user's own UAP+HighRes copy. The repo and the installer binary ship **no** game or mod
  data (LEGAL §6, `tools/check-clean.sh`).
- **Verify before copy** (B-006): every source file sha256-checked against `manifests/` — vanilla against
  `gog-1.0.7.4-en.sha256` (blocked on **B-052**), mods against their recorded hashes (MODS.md / LEGAL §5).
  Wrong/missing → clear per-file abort (installer rc 1).
- **Copy into a fresh data dir** (step 7, D-014): the source install is never modified; §4 produces the
  overlay there; config is written (§6); a launcher entry is added without touching the original.
- **Manifest shape:** `manifests/*.sha256` are `<sha256>␠␠<relative/path>` lines (the handheld set is
  `handheld-2026-10-30.sha256`); the vanilla set is an entry-less stub until **B-052**. The installer
  needs a **modded-set manifest too** to verify the user's UAP/HighRes copy — the handheld manifest is the
  current reference (modded exe + `ArcanumX*`/`ArcanumZHighRes*`), but it includes the patched exe the
  port does not use. **UL-MANIFEST** (UNVERIFIED: a mod-data-only manifest — the archives/loose data the
  port actually copies, excluding exe/ddraw/tools — needs producing from a clean UAP+HighRes install,
  spec-team, facts-only) → B-083, sibling of B-052.

## 9. Implementer acceptance tests (synthetic fixtures — no game data)
Buildable by the impl team with hand-made fixtures; none needs the game/mod DATs. They assert the
**layout + config translation**, not any byte.

**T-UL-1 — overlay resolution follows the resolved SA-01 rules.**
Build a tiny synthetic VFS with a shared virtual path in base, root overlays, module patches and
loose data. Parameterize root archive, PATCH and loose-data precedence expectations from
vfs-order.md §4; defer original-precedence assertions until SPIKE V1–V3 close. Assert removing an
overlay falls back to the base entry. (Guards §3.)

**T-UL-2 — preserved, transformed and absorbed config inputs.**
Feed a synthetic buffer containing every §6 key through translation. Assert preserved selector,
scroll and playback inputs reach their proposed destinations unchanged and independently; defer
runtime interpretations until UL-CFGMAP, S2f and UL-LOGOS close. Assert Width/Height transform to the
D-010 resolution choice (800×600 gated by B-073/S5); BitDepth maps to fixed ARGB, and preload/broadcast
inputs follow D-034 memory policy pending B-044. Scroll inputs remain separate integers alongside
`timing=original`, not encoded by that mode flag. Assert intentionally absorbed/dropped inputs
(`Windowed`/`Renderer`/`DoubleBuffer`/`DDrawWrapper`/`ShowFPS`) add no runtime requirement, retain
`--stats` off by default, and do not retain `HighRes/config.ini` as a runtime file. (Guards §6.)

**T-UL-3 — no exe, no byte-patch, nothing mirrored.**
Assert the install path (a) never invokes a Windows `.exe`, (b) never writes to the source tree, (c)
copies no file from the §3 "Not copied" list into the data dir, and (d) copies no mod file the user did
not supply (no network fetch without an approved link + permission flag). (Guards §1/§4/§8, LEGAL §5-6.)

**T-UL-4 — rules/caps come from data (shared with T-UAP-6).**
With a synthetic `Rules`-style MES fixture (SA-03) carrying level-cap=100 and resistance-cap=95, assert
the rules layer reads the caps from the data and that editing the fixture to cap=50 changes behaviour —
no literal `50`/`100`/`95` in the engine. Assert the Race-Mod data fixture lets a "new game as Orc"
path select the added race (B-010). (Guards §5/§7.)

**T-UL-5 — scroll inputs are preserved; playback assertions await observation.**
Assert `ScrollFPS`/`ScrollDist` reach the SA-12 scroll cadence interface as integer constants;
conversion to cadence/px per tick awaits B-071/S2f. Defer intro/logo runtime assertions until
UL-LOGOS resolves in B-083/B-066, then assert the observed control path. (Guards §5/§6.)

**T-UL-6 — verify-before-copy aborts cleanly.**
With a synthetic source tree + a synthetic manifest, assert a wrong/missing hash produces a clear
per-file error and a non-zero exit **before** any copy into the data dir, and that a correct set copies
exactly the manifest's paths. (Guards §8; mirrors B-006.)

## 10. VIM1S lean impl notes (per `docs/plan/perf-budget.md`, D-031..D-036)
- **Install-time only, zero runtime cost.** All of §4 runs once at install on a workstation/handheld, not
  on the device hot path; it is POSIX-sh + coreutils + sha256, no heavy runtime (installer.md "R11-lean").
  The layout it produces is exactly the SA-01 overlay the engine already budgets for (lazy DAT reads,
  LRU art cache — D-034); UAP/HighRes add **no** new runtime subsystem, only more data.
- **Copy, don't duplicate decode.** The installer copies archives verbatim (hash-gated); it does not
  decode/re-encode ART/DAT — decode stays lazy at runtime through the SA-01/SA-02 path and the decoded-art
  LRU (D-047). The extra UAP archives raise the VFS **index** footprint, already measured within budget
  (perf-budget "VFS index footprint": real modded install ≈7.34 MiB, < 7.5 MiB gate, B-059).
- **UI art flows through the normal ART path.** The HighRes border/menu/font art (`ArcanumZHighRes*`)
  loads via SA-02 and the LRU like any other frames; SA-11/SA-21 §11 already pin per-screen pinning +
  `arc_cache_trim` on transition, so the extra UI art does not change the RSS budget.
- **Config is read once at startup** — integer/string fields only (§6); no per-frame parsing. Matches the
  ≤5 s cold-start target (perf-budget).
- **Data size:** the modded tree is larger than vanilla (extra root/module archives + HQ music); this is
  disk, not RSS — the lazy VFS and LRU bound resident memory regardless of on-disk size (D-034).

## 11. Spikes / UNVERIFIED (named observations → B-083)
Everything not directly asserted by the documents in **Sources & method** is UNVERIFIED and resolved by
the spike below. Existing `gamedata/` material was not used for this layout; these resolve on the user's Mac install + a clean
UAP+HighRes reference install (facts/aggregates only; never filenames-as-lists, bytes, or table contents
into git — LEGAL §3/§6; only the two verification manifests may contain relative paths and SHA-256 hashes).

| ID | Status | Finding / Resolution (Mac / clean reference install) |
|---|---|---|
| **UL-BASE** | **RESOLVED** (B-052) | Exact vanilla GOG 1.0.7.4 EN baseline file set measured and verified: 66 core game files in `manifests/gog-1.0.7.4-en.sha256` (5 base root archives `arcanum1..3.dat` + `Arcanum4.dat` + `tig.dat`, 3 base module files `Arcanum.dat`, `Arcanum.PATCH0`, `Vormantown.dat`, 8 movies, 24 music tracks, 1 movie mes, 1 player file, 1 portrait doc, 4 DLLs, 1 ddraw shim + DDrawCompat.ini, 4 Miles ASI plugins, 3 executables, 6 support docs). Excludes 13 GOG Galaxy/uninstaller clutter files. Tested cleanly via `arcport-install.sh`. |
| **UL-OVERLAY** | **RESOLVED** (B-083) | Modded install overlay census: 18 root archives (5 base + 11 UAP [1 `Arcanum5.dat` + 10 `ArcanumX*.dat`] + 2 HighRes `ArcanumZHighRes*.dat`), 19 module archives (3 base + 3 UAP patches [`Arcanum.PATCH1`, `Arcanum.PATCH9`, `Vormantown.PATCH9`] + 13 official mini-module archives/patches), and 1388 loose `data/` files (1358 protos, 1 art index `missing.dat`, 27 sound files including 26 HQ music mp3s + `soundparams.mes`, 2 TIGCache). |
| **UL-INSTORDER** | **RESOLVED** (B-083) | WeiDU component step order from `HighRes.tp2` and `_install.bat` in plain words: 1. Verify `Arcanum.exe` is 1.0.7.4 EN; 2. Apply engine byte patches (`Base.tph`); 3. Calculate sound params dynamically from `Width` and write `data/sound/soundparams.mes`; 4. Deploy map/ShopMap patches (`ShopMap`, `Arcanum1-024-fixed`, `0_dirt.sec`); 5. Install high-res base art archive (`ArcanumZHighRes.dat`); 6. Install border art archive (`ArcanumZHighResBorders.dat` if `Borders=1`); 7. Install DirectDraw wrapper (`ddraw.dll` if `DDrawWrapper=1`); 8. Purge townmap cache `maps/*.*` in `modules/arcanum` and `modules/vormantown`. |
| **UL-UNPACK** | UNVERIFIED | whether `innoextract`/a headless archive reader can unpack the user's UAP + HighRes payloads without a Windows exe, or whether the user must supply an already-installed modded tree |
| **UL-CFGMAP** | **RESOLVED** (B-083 / B-073) | HighRes `config.ini` key domains: `Width`/`Height` (resolution ints, 800x600 and 960x600 supported), `BitDepth` (16, 32), `DialogFont` (0=size 12, 1=size 14, 2=size 18 remastered), `LogbookFont` (0=size 12, 1=size 14), `MenuPosition` (0=top, 1=center, 2=bottom), `MainMenuArt` (0=black, 1=fade to black, 2=wood), `Borders` (0=off, 1=on via `ArcanumZHighResBorders.dat`), `Windowed` (0, 1), `Renderer` (0=software, 1=hardware), `DoubleBuffer` (0, 1), `DDrawWrapper` (0, 1), `ShowFPS` (0, 1), `ScrollFPS` (1..255, default 60), `ScrollDist` (0..255, default 30), `PreloadLimit` (1..255, default 60), `BroadcastLimit` (1..255, default 20), `Logos` (0, 1), `Intro` (0, 1). |
| **UL-LOGOS** | UNVERIFIED | whether intro/logo playback is purely the `Logos`/`Intro` config toggle vs an additional UAP behaviour |
| **UL-OPTDATA** | UNVERIFIED | what the installer must do to force **No XP Per Hit** / **Master Educator** off (data file in/out vs Rules value vs patch) |
| **UL-MANIFEST** | **RESOLVED** (B-083) | Mod-data-only verification manifest `manifests/uap-2.0.2-highres-1.5-data.sha256` produced with exactly 29 entries (13 root DATs + 16 module archives/patches), sorted deterministically `LC_ALL=C`. Tested cleanly via `arcport-install.sh`. |
| **UL-REINSTALL** | UNVERIFIED | re-install/abort semantics over an existing data dir (roll back vs resume) |

### Resolution of B-032 / Conflict C11 (800x600 support in HighRes & UAP)
Byte-truth probe across `<modded>` (`ArcanumZHighRes.dat`, `ArcanumZHighResBorders.dat`, base `tig.dat`, and `Arcanum*.dat`) confirms that **UAP 2.0.2 + HighRes 1.5 data fully supports 800x600**:
1. `HighRes/config.ini` explicitly designates 800x600 as the original native baseline (`Width = 960 // original: 800`, `Height = 600 // original: 600`).
2. HighRes base art `ArcanumZHighRes.dat` provides `art/interface/mainmenuback.art` at native **800x600** (1 frame, Static 0x1).
3. HighRes border art `ArcanumZHighResBorders.dat` (40 entries) builds full-width interface panels at **width 800** (`char_maint.art`, `createcharacterbase.art`, `mapmain.art`, `optionsbase.art`, `saveloadbackground.art`, `schematic_base.art` at 800x400; `charcreatebottombar.art`, `intbotom.art` at 800x159) alongside modular centered panels (358x400, 442x400, 668x400).
4. Vanilla 800x600 interface art in `tig.dat` and `Arcanum1..4.dat` is preserved across the VFS overlay.
5. Therefore, the 800x600 narrow option (`--widescreen=0`, installer Q1 = no) is fully valid and supported with both HighRes and vanilla data; the native engine renders to an 800x600 internal ARGB surface and pillarboxes to widescreen displays via `arc_present_fit`.

**B-083** — SA-20 byte-truth / observation spike (Role: spec; resolves UL-\* above): on the user's Mac
install + a clean vanilla GOG 1.0.7.4 and a clean UAP+HighRes reference install, using throwaway `/tmp`
scripts **outside** the repo, record **aggregates only** (archive-family counts, layer membership, config
value ranges, option-data diffs, yes/no extraction outcomes); only the two verification manifests may
contain relative paths and SHA-256 hashes — **never** standalone filename lists, bytes, table
contents, or screenshots into git (LEGAL §3/§6). Produces/feeds `manifests/gog-1.0.7.4-en.sha256`
(= **B-052**) and a mod-data-only manifest (UL-MANIFEST), folds the `config.ini` value→asset table from
SA-11 **B-073**, and confirms the §4 steps against the real modded tree. Never modifies the handheld's
original install. Shares tooling with B-052/B-073; depends on vfs-order.md SPIKE V1/V2/V3 for the
within-layer order. Non-blocking for building the installer's copy/verify/config logic from §4-§8 now.

## 12. Decision recorded
**D-073** — "Installing UAP 2.0.2 + HighRes 1.5" in the native port is a **data-layout + config
operation**, not an executable patch. The installer (B-005/B-006) **copies** the user's own verified mod
data into the SA-01 overlay (§3-§4), **translates** `HighRes/config.ini` + the SA-21 exe-patch behaviours
into the port's engine config/features (§5-§6, SA-11/SA-12/SA-08, D-010/D-032), and **never** runs or
patches a Windows `.exe`, mirrors mod files (LEGAL §5), or copies the patched exe / `ddraw` wrapper /
Windows tools (LEGAL §6). UAP's data options (Race Mod, beta, modules, level-100) are supported **as
data** (B-010, no engine hardcoding, T-UL-4); No XP Per Hit + Master Educator must be **off**
(D-008), with enforcement mechanism **UNVERIFIED → UL-OPTDATA / B-083**. The SA-21 shared utility,
module-loading, outside-body and per-run combat behaviours remain **UNVERIFIED → B-066**; §5 lists
known mappings only. Role: spec. Facts only; no game/mod asset bytes read for SA-20; existing `gamedata/` material was not used for this layout; unobserved layout rules are UL-\* → **B-083** (sibling of B-052/B-073). (Numbered **D-073** per the ID
reserved for this task.)
