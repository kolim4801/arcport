# SA-13 · Line-of-sight & visibility model (`wallcheck`, fog-of-war)

Facts-only spec (LEGAL §3) for **M3** — the runtime line-of-sight / visibility system. Unlike SA-02..SA-07 /
SA-10 / SA-17 this is **not an on-disk file format**: SA-05 §7 and SA-10 §6 already established (spikes
MS-WALLCHECK / TM-WALLCHECK) that FINDINGS §3's `wallcheck` engine module is a **runtime routine**, not a
`.wallcheck`-style asset. So this doc specifies a **behaviour contract** — the inputs LOS reads (all of them
already-specified file data), the query it answers, the visibility states it produces, and the clamp it feeds
the co-op leash — and marks the exact original algorithm `UNVERIFIED` pending observation.

Impl builds the LOS module from this contract + the permissive sources; it never reads decompiler output,
`gamedata/rea/`, or arcanum-ce source.

**Sources & method**
- **Observation of the user's binary** (Art. 5(3), facts): FINDINGS §3 lists the engine modules `wallcheck`,
  `map`, `sector`, `object/obj/objlist`, `location`, and the UI module `Intgame` (clock / spell maintain /
  hotkeys); FINDINGS §4 lists `Rules\*.mes` including **`Lighting Schemes`**, the town-map fog `.tmf` extension
  (2 refs under `.tmf`/`.tmn`), and `WorldMap\WorldMap.mes`. No LOS algorithm bytes were dumped here — the
  `wallcheck`/`object` routines are **observed behaviour**, not transcribed code.
- **Already-specified inputs** (facts, this repo): the per-tile **blocked-tile bitmask** (SA-05 §3.8, 512 B =
  4096 bits, set bit = tile blocked), **`SectorLightFlags`** (SA-05 §3.1.1: `Off`/`Dark`/`Animating`/`Indoor`/
  `Outdoor`) and the per-light records (SA-05 §3.1), the **`Wall` object** (type 0) with its `WallFlags` i32
  (SA-05 §6 / SA-04), **portal** objects and their open/closed state, the per-sector townmap/light-scheme block
  (SA-05 §3.7 `lightSchemeIdx`), the whole-sector `map.sbf` blocking (SA-10 §4.3), the tile `LOCATION` maths
  (SA-05 §4.1 / SA-10 §4), and the **town-map fog `.tmf`** persisted in saves (SA-17 §5, ArcNET
  `TownMapFogFormat`).
- **Script surface** (facts, SA-06 `script-vm.md`): the condition opcodes that *are* LOS/visibility queries —
  `SCT 28 ObjCanSeeObj` ("object can see another object (LOS, SA-13)"), `SCT 29 ObjCanHearObj`,
  `SCT 34 ObjWithinRange`, `SCT 15 ObjIsInvisible`, `SCT 51 Prowling`, `SCT 1 Daytime`, `SCT 45 SectorIsBlocked`;
  and the actions `SAT 113 UnfogTownmap`, `SAT 44/102 Teleport/FadeAndTeleport`. These pin *that* the engine
  exposes a "can A see B" primitive and a town-map reveal primitive; the opcode **effects** themselves are
  `UNVERIFIED` (SA-06 B-062).
- **OpenTemple** (`GrognardsFromHell/OpenTemple`, ToEE — a **sibling Troika engine, not Arcanum**; facts only,
  cross-engine corroboration): its line-of-sight uses a per-sector blocking model + a tile walk between observer
  and target, and a day/night light-scheme system. Used only to corroborate the *shape* of the model that the
  Arcanum module names already imply; **any ToEE-only detail is flagged, never adopted as an Arcanum fact.**
- **vleon1/Arkanum**, terra-arcanum modding docs (no licence → facts only, no code copied): corroborate that
  Arcanum has a fog-of-war / explored overlay and a town map with a persisted explored mask.
- **Not observed here:** no game data and **no running oracle on this box** (`gamedata/` is git-ignored and
  holds executables + gitignored REA output only). Every *rule* below — the LOS geometry, the sight-range
  numbers, the darkness→range relation, the exact blocking-flag → sight-occlusion mapping, and the explored-state
  persistence path — is a **behaviour contract to confirm under Proton on the user's Mac**, marked `UNVERIFIED`
  inline and deferred to the observation spike **B-072** (§13 observation checks, §14 spikes). What is firm here
  is the **data plumbing** (which already-specified fields LOS consumes) and the **port-side contract** (a
  deterministic, integer, float-free query, §5) that the impl team can build and unit-test with synthetic grids
  today and later tune to match the oracle.

> **Why a contract, not a decode.** LOS has no file. The honest deliverable is: (1) the *inputs* (all firm,
> cross-referenced to the format specs), (2) a *deterministic port algorithm* that is correct-by-construction
> for the co-op clamp and unit-testable without game data, and (3) a list of what must be *measured* against the
> original so the port's visibility matches it tile-for-tile. The original's internal geometry (supercover walk
> vs shadow-cast vs a precomputed per-sector table) is `UNVERIFIED`; the port picks the simplest deterministic
> one (§5.2) and B-072 confirms the observable result matches.

## 1. Three distinct visibility layers (do not conflate)
Arcanum has **three** separate "what can be seen" systems. This doc covers all three and keeps them apart:

| Layer | Granularity | Lives where | Persisted? | Feeds |
|---|---|---|---|---|
| **A. Tactical LOS** | per tile / per object, every logic tick | runtime (`wallcheck`/`object`) | no (recomputed) | AI targeting, ranged attacks, stealth detection, the player's lit view, scripts (`ObjCanSeeObj`), the **co-op clamp** |
| **B. Local explored / fog-of-war** | per tile of the current map | runtime overlay | **UNVERIFIED** (whether, and where, the iso-view explored mask is saved → B-072) | the dimmed/black rendering of never-seen tiles on the main iso view |
| **C. Town-map fog** | per cell of the *town/overview* map | the town-map subsystem | **yes** — `.tmf` per map (SA-17 §5, `SAT 113 UnfogTownmap` reveals it) | the town/world overview map's revealed regions |

- **A (tactical LOS)** is the heart of this spec and the thing the co-op leash needs (§9). It is pure runtime
  computation over the §2 inputs; nothing about it is saved.
- **B (local fog-of-war)** is the iso-view "you haven't been here" darkening. That the overlay exists is
  corroborated (vleon1/terra-arcanum); whether the *per-tile explored bits of the main map* are persisted (and
  if so, as what) is `UNVERIFIED` — the only explored mask a permissive source pins to a save payload is the
  **town map** (`.tmf`, layer C). Treat B as runtime-derived from A until B-072 says otherwise (§7).
- **C (town-map fog)** is the overview map's revealed regions, persisted as a `.tmf` per map inside the save
  `.tfaf` tree (SA-17 §5) and revealed by `SAT 113 UnfogTownmap`. Its **mask bit layout is SA-17/B-070
  territory** (the save reader keeps it `Raw`/`TownMapFogFormat`); this doc only records its role and its link to
  the reveal opcode and the explored concept. Do not confuse the town-map `.tmf` with the tactical LOS of layer
  A — they are different resolutions and different subsystems.

## 2. Inputs to tactical LOS (all already specified — this doc only wires them)
LOS reads these and **nothing new on disk**. Each input is a firm fact from the referenced spec; the only open
question is how LOS *combines* them (§5, UNVERIFIED geometry → B-072).

| Input | Source spec | What LOS uses it for | Blocking sense |
|---|---|---|---|
| Per-tile **blocked bitmask** (512 B, 4096 bits) | SA-05 §3.8 | base tile passability grid; a set bit = tile **movement-blocked** | movement; **sight-block is a separate question → §3** |
| **`Wall` object** (type 0) + `WallFlags` i32 | SA-05 §6, SA-04 | wall occlusion between tiles | sight + movement (per flag, §3) |
| **Portal** objects + open/closed state | SA-05 §6; `SCT 36 ObjIsOpen`, `44 CanOpenPortal` | a doorway: closed occludes, open is see-through | sight + movement, state-dependent |
| **Blocking scenery / critters** | SA-05 §6 object bodies | large objects that block sight/movement | per object (§3) |
| Per-sector **lights** + `SectorLightFlags` | SA-05 §3.1/§3.1.1 | the lighting that gates *how far* one can see (§4) | not blocking — gates range |
| Per-sector `lightSchemeIdx` + `Rules\*.mes` **Lighting Schemes** | SA-05 §3.7; FINDINGS §4 | map/time-of-day ambient light level | gates range (§4) |
| In-game **time of day** (`SCT 1 Daytime`) | SA-12 timing clock | day/night ambient selection | gates range (§4) |
| Whole-sector **`map.sbf`** blocking | SA-10 §4.3 | sectors off the playable area | coarse; world/travel, not tile LOS |
| Tile `LOCATION` / sector maths | SA-05 §4, SA-10 §4 | observer/target tile coords, sector lookup | — |

All indices are integer tile coordinates; LOS never touches floating point (§5.2, D-026).

## 3. Blocking flags — movement-blocked vs sight-blocked (the central input unknown)
The co-op leash already consumes the **blocked bitmask** as *movement* passability (SA-05 §3.8,
`arc_coop_world.walkable`). **LOS needs a potentially different predicate: "does this tile/edge block
sight?"** The two are not identical in an isometric RPG:

- A **wall** or a **closed door/portal** blocks both movement and sight.
- A **window / low fence / rubble** may block movement but **not** sight (you can see over/through it).
- An **open portal** blocks neither.
- A **tall object** (a bookcase) may block sight but sits on a movement-blocked tile anyway.

So the port models **two tile predicates**, both derived from the §2 inputs:

| Predicate | Definition (port contract) | Source of the bit |
|---|---|---|
| `tile_blocks_move(t)` | movement impassable | SA-05 §3.8 blocked bitmask **OR** a movement-blocking object on `t` |
| `tile_blocks_sight(t)` | occludes line-of-sight | a **sight-blocking** wall/portal/object on `t` (a `WallFlags` sight bit; a closed portal) |

- **Which `WallFlags` bit means "blocks vision"**, and whether the §3.8 blocked bitmask *alone* ever implies
  sight-blocking (vs always requiring a wall/object), is `UNVERIFIED → B-072` (spike **LOS-FLAG**). SA-05 §6
  pins the `Wall` type and the presence of a `WallFlags` i32 but not the bit meanings (SA-04 wire-type table, P1).
- Until LOS-FLAG closes, the reader exposes `tile_blocks_sight` behind **one resolver** (like the PRO wire-type
  resolver callback, SA-04 P1): a default that treats **walls and closed portals as sight-blocking** and
  everything else as sight-transparent, and **stops/flags** an un-modelled `WallFlags` bit rather than guessing
  (mirrors SA-06 §5's unknown-opcode stop and SA-04 §4's unknown-bit stop). The co-op clamp (§9) is correct
  under either resolution because it intersects with range ∩ viewport regardless.
  - **Boolean contract.** `tile_blocks_sight` (and the `visible` hook it feeds, §9) returns a **strict boolean**
    — `0` = sight-transparent, non-zero = sight-blocking — and the un-modelled-bit **stop/flag is raised
    out-of-band** (an assert / error channel), never encoded as a sentinel return value. Consumers test the
    result with `!= 0` (`src/coop` reads `arc_coop_world.visible` that way), so a diagnostic value such as `-1`
    returned through the callback would be mis-read as "blocks sight / visible"; the diagnostic must stay off the
    callback's return path. Where the resolver cannot continue it **stops the query** rather than returning a
    boolean at all.

## 4. Light & darkness — how lighting gates *seeing* (not blocking)
Lighting does **not** occlude; it bounds **how far** an observer can see and whether a target in darkness is
seen at all. Inputs: the per-sector lights (SA-05 §3.1), each light's `SectorLightFlags` (SA-05 §3.1.1 —
`Off`/`Dark`/`Animating`/`Indoor`/`Outdoor`), the sector `lightSchemeIdx` (SA-05 §3.7), the `Rules\*.mes`
**Lighting Schemes** table (FINDINGS §4), and the time of day (SA-12, `SCT 1 Daytime`).

Port contract (the *relation*, numbers `UNVERIFIED`):

| Ambient condition | Effect on sight | Status |
|---|---|---|
| Full daylight / lit indoor | sight range = observer's base range | contract |
| Night / dim scheme | reduced effective sight range | relation firm (**range shrinks**); amount `UNVERIFIED` → LOS-LIGHT |
| A tile under a `Dark` light (SA-05 §3.1.1 `Dark=0x02`) or unlit | a target standing there is harder/impossible to see beyond a short radius | contract; thresholds `UNVERIFIED` → LOS-LIGHT |
| `Off` light (`0x01`) | contributes no illumination | fact (flag) |
| `Indoor`/`Outdoor` flags | select which lights apply under the current scheme / weather | fact (flag); exact selection `UNVERIFIED` → LOS-LIGHT |

- The **effective sight range** is the port model. Darkness enters from **two sources only — the observer and
  the target endpoint** — combined by taking the **more restrictive (minimum)** allowed distance:

  > `R_eff(obs, tgt_tile) = clamp( min( R_ambient(obs), R_target(tgt_tile) ), R_min, R_base )`
  >
  > - `R_ambient(obs) = R_base − ambient_penalty(scheme@obs_sector, time_of_day)` — the observer's lighting
  >   scheme bounds how far they see (night/dim ⇒ shorter).
  > - `R_target(tgt_tile) = R_base` if the target's tile is lit, else a short `R_dark` if that tile is `Dark`
  >   (SA-05 §3.1.1 `Dark=0x02`) or unlit — a target standing in darkness is only seen up close.

  **Path darkness does *not* contribute:** darkness along the line between `obs` and `tgt` is never an occluder
  (only `tile_blocks_sight` occludes, §3); only the two endpoints' light gates range. This makes the combination
  rule unambiguous — two implementations evaluating the same `(obs, tgt)` get the same `R_eff` and the same
  visible set. `R_base`, `R_min`, `R_dark` and `ambient_penalty(scheme, time)` are **numbers to measure** under
  Proton (B-072, LOS-LIGHT / LOS-RANGE) and must be integer (tiles) so the sim stays deterministic (D-026).
- **Light flicker/animation** (`Animating=0x04`) is a render concern, **not** a sim-visibility input — LOS must
  not depend on an animating light's phase or the trace would diverge (D-025). Visibility uses the *scheme-level*
  ambient, not the per-frame flicker (contract; confirm the original does the same → LOS-LIGHT).
- Day/night ambient is driven by the SA-12 fixed-ms clock's in-game hour (`SCT 97 GetCurrentHour`), never wall
  time, so lighting-gated LOS is identical across x86_64/aarch64.

## 5. The LOS query — contract & chosen algorithm
### 5.1 The primitive the engine exposes (fact)
The script layer exposes `can_see(A, B)` as **`SCT 28 ObjCanSeeObj`** ("object can see another object (LOS,
SA-13)", SA-06 §5.1) and a hearing analogue `SCT 29 ObjCanHearObj`; range alone is `SCT 34 ObjWithinRange`.
That these primitives exist is a fact; the port implements them over §2–§4.

### 5.2 Port algorithm — two queries: tile visibility vs object visibility
LOS answers **two distinct questions**, and the port keeps them separate so object identity can never leak into
terrain visibility:

- **`tile_visible(obs, t)` — the tile query.** "Can an observer at tile `obs` see tile `t`?" over **range ∩
  geometry ∩ light only**, no object identity. This is what the visibility-state grid (§6), the renderer (layer
  B) and the **co-op clamp (§9)** use. `tile_visible` returns true iff **all** hold, evaluated **in this order** —
  the range check (1) runs first and the supercover walk (2) runs **only** when (1) passes, so the walk is bounded
  by `R_eff ≤ R_base` and never scales with target distance (this is what makes the §5.3 cost and the T-LOS-10 (b)
  step bound hold):
  1. **Range:** `tile_dist(obs, t) ≤ R_eff(obs, t)` — the lighting-gated range from §4 (observer ambient ∩
     target-tile darkness, combined by the `min` rule there); `tile_dist` is the engine's tile metric (**Chebyshev
     vs Euclidean-squared is `UNVERIFIED` → LOS-METRIC**; the co-op fallback uses Chebyshev radius 7, D-040).
  2. **Geometry (unobstructed line):** walk the tiles on the line from `obs` to `t` with a **deterministic
     integer supercover line** (Bresenham-family, covering every tile the segment crosses); the line is blocked
     if any **intermediate** tile has `tile_blocks_sight` set (§3). Endpoints are excluded (you can see a target
     standing *in* a doorway/next to a wall).
  3. **Light:** the §4 darkness gate is already folded into `R_eff(obs, t)` in (1); `tile_visible` holds no other
     light term.

- **`ObjCanSeeObj(obs, tgt)` — the object query** (the `SCT 28` primitive, §5.1). A thin wrapper around the tile
  query: returns true iff `tile_visible(obs, tile(tgt))` **and**:
  4. **Target not hidden:** `tgt` is not `ObjIsInvisible` (SCT 15) unless `obs` has see-invisible, and not
     successfully `Prowling`/stealthed (SCT 51) beyond `obs`'s detection (the spot-vs-prowl contest is SA-16 AI
     territory; LOS supplies only the *geometry+range+light* of the tile query, then defers the stealth contest).
     This clause lives **only** in the object wrapper — it never enters `tile_visible`, so an invisible or
     prowling *object* standing on a tile cannot change that tile's visibility state, the terrain the renderer
     draws, or the co-op leash result (§9).

- **Naming.** `can_see` is the informal umbrella for "the LOS query"; where the target is a bare **tile** (the
  §12 fixture and the geometry/range/light tests T-LOS-1..7) `can_see` ≡ `tile_visible`, and where it is an
  **object** it ≡ `ObjCanSeeObj`. Only the object form applies clause (4).
- The **supercover integer walk** is the port's chosen geometry because it is simple, deterministic, allocation-
  free and unit-testable on a synthetic grid (§11–§12). Whether the original uses exactly this, a symmetric
  "both diagonal neighbours must block" rule at corners, edge-based wall occlusion, or a precomputed per-sector
  visibility table is **`UNVERIFIED → B-072` (LOS-GEOM)**; B-072 compares the port's visible set against the
  oracle's and tunes the corner/edge rule to match. The *contract* — monotone in blocking, symmetric
  (`line_blocked(A,B)` observable-equal to `line_blocked(B,A)` for the geometry term), and deterministic — holds
  under any resolution.
- **Symmetry caveat:** range+light make `tile_visible` **not** fully symmetric (a critter in daylight may see a
  PC standing in a dark doorway who cannot see it); only the *geometry* term is symmetric. The port keeps the
  asymmetry (contract; confirm → B-072).

### 5.3 Cost & bounding (VIM1S)
Each `can_see` is `O(1)` for out-of-range targets (rejected by the range check before any walk) and otherwise `O(tile_dist) ≤ O(R_base)` integer steps (the supercover walk touches up to `2·R_base + 1` cells on a
diagonal — a small constant multiple of `R_base`, not the tile count; see T-LOS-10 (b)). AI/ranged callers issue
a bounded number per tick; the per-tick LOS work is capped like the co-op BFS (D-040) and the script loop
budget (SA-06 §11) so a crowd of critters cannot blow the 16.6 ms tick (perf-budget CPU row). No heap, no FPU
(§10).

## 6. Visibility states (the enumeration the renderer & clamp consume)
A tile, from a given observer (normally the PC / the party), is in exactly one **visibility state** this tick:

| State | Meaning | Rendering (layer B) | In co-op "visible" set (§9)? |
|---|---|---|---|
| `UNEXPLORED` | never seen | black / fogged | no |
| `EXPLORED` | seen before, not currently in LOS | terrain remembered, dimmed; dynamic objects **not** shown live | no |
| `VISIBLE` | currently passes `tile_visible` from the party (range ∩ geometry ∩ light — the **tile** query, §5.2, no object identity) | fully lit, live objects | **yes** (then ∩ viewport) |

Plus per-tile modifiers that *produce* the state: `blocked_move`, `blocks_sight`, `dark`, `lit`. The state
machine (driven by `tile_visible`, never the object wrapper — a prowling/invisible object never changes a
tile's state):
- `UNEXPLORED → VISIBLE` when the tile first enters `tile_visible`; `VISIBLE` latches `EXPLORED` when it leaves.
- `EXPLORED` never returns to `UNEXPLORED` within a map session (explored is monotone — you don't "forget").
- Whether `EXPLORED` persists across save/load for the **iso view** is `UNVERIFIED` (§1 layer B, §7); the
  **town-map** explored state does persist (`.tmf`, layer C).
- The **co-op visible set** is the set of `VISIBLE` tiles for the **party/P1** (§9).

## 7. Fog-of-war / explored state & its persistence link to saves
- **Town-map fog (layer C) — persisted (fact).** Each map's town/overview explored mask is a `.tmf` payload in
  the save `.tfaf` tree (SA-17 §5 "Town-map fog … per-map explored/fog-of-war mask — ArcNET `TownMapFogFormat`").
  Revealed by `SAT 113 UnfogTownmap` (a script can unfog a town). The **`.tmf` bit layout + whether the mask is
  per-tile or per-town-cell is SA-17/B-070** (the save reader keeps it `Raw` until pinned); SA-13 only records
  that the explored concept maps onto this payload and this opcode.
- **Iso-view local fog (layer B) — persistence `UNVERIFIED`.** No permissive source pins a *main-map* explored
  mask to a save payload. Options, to resolve in B-072 / cross-check with SA-17 B-070:
  (a) the iso explored state is **recomputed** from the party position / not persisted (reasonable: re-deriving
  `EXPLORED` from `VISIBLE` on load loses only the dim-memory of empty terrain); (b) it rides the mutated `.sec`
  per-map state (SA-05 §1–§5, saved per SA-17 §6) as an extra per-tile bit; (c) it is folded into the `.tmf`.
  **The port's default (contract): recompute iso fog from LOS on load; persist only the town-map `.tmf`** — the
  minimal, save-compatible choice that never writes a non-vanilla field (same discipline as the co-op `coop.sav`
  sidecar, SA-17/D-060). Confirm against the oracle → B-072 (LOS-FOG).
- **Co-op note:** the fog/explored state is **shared** (one party, one camera, D-035) — there is no per-player
  fog. P2 sees exactly P1's explored/visible set; this is consistent with the visibility clamp (§9).

## 8. Which actors use LOS (callers)
| Caller | Uses | Spec | Notes |
|---|---|---|---|
| **Player view / rendering** | the party's `VISIBLE`/`EXPLORED` set → what is drawn lit vs dim vs black | §6 (layer B) | one camera on P1 (coop.md); fog is the party's, not per-player |
| **AI target acquisition** | `can_see(critter, PC/party)` to decide aggression / pursuit | SA-16 AI | gated by range+light+geometry; stealth contest is SA-16 |
| **Ranged attacks / spells** | `can_see(attacker, target)` + range before a ranged/thrown/targeted-spell action resolves | SA-08 combat, SA-09 magick | LOS is a precondition; damage/AP are SA-08 |
| **Stealth / prowling** | `Prowling` (SCT 51) + `ObjIsInvisible` (SCT 15) modify whether a prowler is *seen* even when in LOS | §5.2(4) (object wrapper), SA-16 | LOS supplies geometry+range+light; the spot-vs-prowl roll is SA-16 |
| **Scripts** | `ObjCanSeeObj` (28), `ObjCanHearObj` (29), `ObjWithinRange` (34), `SectorIsBlocked` (45) | SA-06 §5.1 | the script VM calls the same primitive |
| **Couch co-op leash** | the party `VISIBLE` set ∩ on-screen viewport → P2 companion clamp | §9, coop.md, D-040 | **the reason SA-13 is on the M3 path** |

Hearing (`ObjCanHearObj`) is a parallel primitive — same range idea, **provisionally** ignores sight-blocking (wall
transparency for sound is **`UNVERIFIED` → B-072**, LOS-HEAR — implement it behind a switch until observed) and may use a larger radius; its model is a thin variant of §5 and its
numbers are `UNVERIFIED → B-072` (LOS-HEAR). It is listed for completeness; combat/AI consume it.

## 9. The co-op visibility clamp this must feed (B-051 / D-040)
This is the concrete M3 deliverable LOS exists to serve. coop.md rule 1 + D-040 require that **P2's controlled
companion is never positioned outside P1's visibility**, every logic tick, where

> **visibility = (LOS ∩ sight-range) ∩ the clamped on-screen viewport** (coop.md; D-017 "∩ on-screen").

Today the leash uses a **fallback**: a Chebyshev tile radius `ARC_COOP_LEASH_RADIUS_TILES = 7` intersected with
the `ARC_COOP_VIEW_W/H_TILES = 15×11` tile viewport (D-040, because SA-13 was unspecified). SA-13 replaces the
radius term with the real LOS set via the existing hook:

- **Hook:** `arc_coop_world.visible` (coop.md / D-040) — the leash already queries a visibility predicate; wire
  it to the **tile** query `tile_visible(party_tile_at_proposed_P1, t)` (§5.2) — *not* the object wrapper, so a
  prowling or invisible critter on a candidate tile can never shrink or expand the leash set — evaluated against
  **where P1 is moving to** (coop.md: "the viewport computed for the *proposed* P1 tile"). `R_eff` (§4) is
  already inside `tile_visible`.
- **What stays (D-040 unchanged):** the leash *behaviour* — hold P1 at the boundary while the companion
  auto-follows on valid pathing (the deterministic bounded BFS over `walkable`, no teleport through walls),
  release when back inside, `regroup` pull, `wait here` release, map transitions move the whole party. SA-13
  only supplies a **more accurate `visible` set**; it does not change the leash logic.
- **Fallback replacement check (B-051):** once `tile_visible` is wired, re-confirm or replace the radius (7) and
  viewport (15×11) defaults against the measured LOS ∩ on-screen set (B-072 LOS-RANGE gives the real sight
  range; SA-11 UI gives the real on-screen tile extent at 960×600). The intersection with the viewport is what
  guarantees P2 is both *in LOS* and *on P1's screen*.
- **Determinism (D-025/D-026):** the clamp runs on the sim/trace path, so `tile_visible` must be the integer,
  float-free query (§5.2); `coop-bench` (B-046) re-runs to confirm the LOS term keeps co-op overhead ≤5% CPU /
  ≤16 MB RAM. The per-tick LOS calls for the clamp are a small constant (one `tile_visible` per candidate companion
  tile, bounded by the BFS node budget).

## 10. UAP / HighRes differences
- **No format change.** LOS reads only already-specified data (§2); UAP 2.0.2 / HighRes 1.5 add **content**
  (maps, objects, lights) through the same SA-01 VFS + SA-04/05 decoders, so the LOS *inputs* are unchanged.
- **HighRes enlarges the viewport.** At 960×600 (vs the original 800×600) the on-screen tile extent is larger
  (SA-11), so **more tiles are on-screen** — but the *tactical LOS geometry/range is unchanged*; only the
  viewport-intersection term of §9 grows. The co-op viewport constant (15×11) is a 960×600 figure to confirm
  against SA-11 (B-051).
- No UAP `.text` cluster in FINDINGS §5/§5.1 / `uap-behaviour.md` is attributed to `wallcheck`/LOS — the UAP
  code footprint is HighRes UI-layout + startup/config + a little turn-based combat (FINDINGS §5 B-063), not a
  visibility-model change. Treat LOS as vanilla behaviour (confirm → B-072).

## 11. VIM1S lean impl notes (per perf-budget.md, D-034/D-036)
- **Integer, float-free, no per-tick heap.** `can_see` is a bounded integer tile walk (§5.2/§5.3); the
  visibility-state grid (§6) is a flat per-tile byte array over the current map's tile grid (row-major, SA-05
  §2), reused in place each tick — no allocation on the hot path (like the compositor's no-heap-per-frame rule,
  B-057, and the co-op BFS, D-040).
- **Reuse the loaded data — hold nothing extra.** The blocked bitmask and tile array are already resident per
  visible sector (SA-05 §9); LOS reads them directly. The `tile_blocks_sight` predicate is computed from the
  resident objects/walls via the §3 resolver; LOS stores only the small per-tile state byte, not a copy of the
  map.
- **Bound the work.** Cap LOS calls per tick (AI + ranged + the co-op clamp) with a fixed budget so a crowded
  sector can't exceed the 16.6 ms tick; the co-op clamp issues `O(BFS node budget)` calls, itself bounded
  (D-040).
- **Determinism across arches (D-025/D-026).** Tile metric, supercover walk, range and the ambient light level
  are all integer; the in-game hour comes from the fixed-ms clock (SA-12), never wall time; animating lights
  (§4) do not enter the sim. The LOS term of the co-op trace must stay bit-identical twice-run (the
  `coop_trace_determinism` ctest already guards the leash; extend it when the LOS hook lands).
- **Lazy & released with the map.** Visibility is per current map; the state grid is released on map transition
  with the rest of the working set (`arc_cache_trim`, D-034). The town-map `.tmf` (layer C) is loaded with the
  save (SA-17), not held resident for the iso view.

## 12. Worked example — one synthetic LOS grid decoded by hand
All values **invented**, derived only from §2–§6 (no game data). An 8×8 tile patch (one sector corner), tiles
`(x,y)`, `x` east, `y` south, index `i = y*8 + x`. A straight wall of sight-blocking tiles runs down column
`x=3` for `y ∈ 1..5` (`tile_blocks_sight` set); every other tile is open and lit (full daylight, so
`R_eff = R_base`; pick `R_base = 10` ≥ grid diagonal so range never gates in this fixture). Observer `O` at
`(1,3)`.

```
      x=0 1 2 3 4 5 6 7
 y=0   .  .  .  .  .  .  .  .
 y=1   .  .  .  #  .  .  .  .
 y=2   .  .  .  #  .  .  .  .
 y=3   .  O  .  #  T  .  .  .      O=observer (1,3)  #=sight-blocking wall  T=(4,3)
 y=4   .  .  .  #  .  .  .  .
 y=5   .  .  .  #  .  .  .  .
 y=6   .  .  .  .  .  .  .  .
 y=7   .  .  .  .  .  .  .  .
```

Supercover line `O(1,3) → T(4,3)` crosses tiles `(2,3)` then `(3,3)` then `(4,3)`. Intermediate `(3,3)` is a
wall (`tile_blocks_sight`), so `can_see(O, T) == false` — **T is occluded.** A target at `(2,2)` (line crosses
`(1,3)→(2,2)`, no intermediate blocker, endpoints excluded) is **visible**. A target at `(6,7)` is **not
visible**: the line `O(1,3)→(6,7)` crosses `(2,4),(3,5),(4,5),(5,6)` and `(3,5)` *is* a wall tile
(`#` spans `y=1..5` in column `x=3`), so the line is **blocked**; a target at `(6,6)` via
`(2,4),(3,4)…` — `(3,4)` is a wall → also blocked. The only open sightlines east of the wall from `O` go
**around** the column ends: e.g. `O(1,3)→(4,0)` crosses `(2,2),(3,1)` — `(3,1)` is a wall → blocked;
`O(1,3)→(5,0)` crosses `(2,2),(3,1),(4,1)` — `(3,1)` wall → blocked. So from `(1,3)` the entire region east of
`x=3` and within the wall's `y`-span is occluded, exactly as a wall should behave.

**Decoded meaning:** with the wall in column 3 (`y=1..5`), `can_see(O,·)` is true for the open west half and the
tiles whose line to `O` does not cross a `#`; it is false for tiles behind the wall. The resulting
visibility-state grid (§6) marks the west tiles `VISIBLE`, the wall-shadowed east tiles `UNEXPLORED` (until the
PC walks around), and latches `EXPLORED` as the PC moves. *The supercover geometry and endpoint-exclusion here
are the port contract (§5.2); the exact corner/edge rule the original uses at the wall ends is `UNVERIFIED`
(B-072 LOS-GEOM) — the fixture pins the port's own deterministic result, which the impl team unit-tests, and
B-072 later confirms it matches the oracle.*

## 13. Implementer acceptance tests (synthetic deterministic LOS fixtures — no game data)
Build these as unit tests over an in-memory tile grid with `tile_blocks_sight` / `tile_blocks_move` / per-tile
light set by the test (no `.sec`/game bytes). All assert the **port contract** (§5.2/§6); they are deterministic
and run on x86_64 + aarch64 identically (D-026). Mark each as "contract — oracle match pending B-072".

**T-LOS-1 — open field, range only.** Empty lit grid, `R_base = 5`. Assert `can_see(O, T)` is true for every
`T` with `tile_dist ≤ 5` and false beyond, with no geometry blocking. (Pins the range term, §5.2(1).)

**T-LOS-2 — single wall occludes.** The §12 fixture (wall in column 3, `y=1..5`), `R_base = 10`. Assert
`can_see((1,3),(4,3)) == false` (line crosses the wall at `(3,3)`); `can_see((1,3),(2,2)) == true`;
`can_see((1,3),(3,3)) == true` (endpoint *is* the wall tile — endpoints excluded, you see the wall itself).

**T-LOS-3 — endpoint exclusion & adjacency.** Observer and target on adjacent tiles with a wall on the target's
tile: `can_see == true` (you see an object standing in/at a doorway). A wall on an **intermediate** tile only
blocks. (Pins §5.2(2) endpoint rule.)

**T-LOS-4 — open vs closed portal.** One tile marked as a portal; with state *closed* ⇒ `tile_blocks_sight` set
⇒ line through it blocked; with state *open* ⇒ not sight-blocking ⇒ line passes. (Pins the portal-state term,
§3; door geometry only — no object decode.)

**T-LOS-5 — move-blocked but sight-open.** A tile with `tile_blocks_move` set but `tile_blocks_sight` clear
(a "window/fence"): `can_see` through it is **true** while `walkable` is **false**. Asserts the two predicates
are independent (§3) — the co-op leash still can't path through it, but LOS sees through it.

**T-LOS-6 — darkness shrinks range (endpoint sources, min rule, §4).** Lit grid gives `tile_visible(O,T)=true`
at `tile_dist = R_base`. (a) **Target darkness:** mark `T`'s own tile `Dark` so `R_target < R_base`; assert the
same `T` is now **not** seen while a nearer `T'` within `R_eff` still is. (b) **Observer darkness:** restore `T`
lit but put `O`'s sector under a dim scheme so `R_ambient < R_base`; assert the far `T` drops out again (the
`min(R_ambient, R_target)` rule, §4). (c) **Path darkness does *not* gate:** mark an intermediate tile on the
`O→T` line `Dark` but leave both endpoints lit; assert `tile_visible(O,T)` is **unchanged** (darkness along the
path is never an occluder — only `tile_blocks_sight` is). Uses integer `R_eff` (contract numbers; B-072
replaces with measured).

**T-LOS-7 — symmetry of the geometry term.** For a wall fixture with equal light and range both ways, assert the
**geometry** result is symmetric: `line_blocked(A,B) == line_blocked(B,A)`. Then with `A` in light and `B` in
dark, assert `tile_visible(A,B) != tile_visible(B,A)` is **allowed** (range/light asymmetry, §5.2 caveat).

**T-LOS-8 — visibility-state machine.** Walk an observer across the §12 grid tick by tick; assert each tile
transitions `UNEXPLORED → VISIBLE` on first sight and latches `EXPLORED` when it leaves LOS, never returning to
`UNEXPLORED` within the session (§6). Assert wall-shadowed tiles stay `UNEXPLORED` until the observer rounds the
wall.

**T-LOS-9 — co-op clamp invariant (the B-051 contract).** On a fixture map, for every proposed P1 tile, compute
`visible = {t : tile_visible(P1_proposed, t)} ∩ viewport(P1_proposed)` and assert that **while P2 controls the
companion** (leash CONTROLLED/REGROUP) the leash holds that companion inside `visible` every tick — the same
invariant `test_coop.c` checks with the radius fallback, re-run with the `tile_visible` hook. Include P1 running
toward a wall (companion held at the boundary, auto-follows around), a blocked path, `regroup`, and a map
transition (whole party moves). The clamp invariant is enforced **only while the slot is P2-controlled**: when
`wait here` releases the slot (D-040/D-046) the companion returns to AI/follow (SPECTATE), so for that scenario
assert the **slot is released** instead of asserting the companion stays inside `visible`. Deterministic trace
hash stable twice-run.

**T-LOS-10 — bounded cost / no heap (measured, not ASan).** ASan catches memory *errors*, not allocation
*count* or algorithmic work, so this test measures both directly. (a) **Zero allocations:** issue `N` `can_see`
calls through a test allocator (a counting hook, or a failing allocator that aborts on any call) and assert the
per-call heap-allocation count is **0** (the state grid is pre-allocated, §11). (b) **Bounded work:** increment
a line-step counter inside the supercover walk and assert total steps ≤ `N · S(R_base)`, where `S(R_base)` is the
**per-call bound proven from the chosen supercover walk + corner rule** — a supercover of a segment of Chebyshev
length ≤ `R_base` touches up to `dx+dy+1 ≤ 2·R_base + 1` cells (a diagonal visits cells at grid corners, so
`R_base` alone is too tight and would reject a correct walk), so `S(R_base) = 2·R_base + 1` is the safe default
(tighten only if the corner rule provably visits fewer). This still catches an accidental whole-grid scan: work
must scale with `R_base`, not with the tile count. Run the same `N` on a small and a large grid and
assert the step total is unchanged by grid size. Guards §5.3/§11.

## 14. Observation & aggregate checks to run under Proton / on the user's Mac (B-072)
Run against the **original under Proton** (the oracle, D-022) and the user's Mac data
(`~/arcanum-native-port-data/`) with throwaway `/tmp` scripts kept **outside the repo**; emit **only** the
aggregates/numbers below — **never game bytes, map/tile values, save bytes or screenshots of original art into
git** (LEGAL §6). Each resolves a §4–§7 unknown.

1. **LOS geometry (LOS-GEOM/LOS-METRIC)** — on a known map with a known wall, place/observe two critters either
   side and compare which target tiles the PC can see with the port's `can_see` predictions in a scratch run
   outside the repo; retain no per-tile results. Measure the tile metric (Chebyshev vs Euclidean) from the
   max-sight-distance shape. Report only the agreement % and the corner/edge rule needed to reach 100%.
2. **Sight range (LOS-RANGE)** — measure the PC's base sight radius in tiles in full daylight (max tile at which
   a critter becomes visible/active); report the integer radius. Cross-check against the co-op fallback 7 (D-040)
   and feed B-051.
3. **Darkness (LOS-LIGHT)** — measure effective sight radius under night / a `Dark`-lit tile / an unlit indoor
   vs daylight; report the integer penalties and whether `Indoor`/`Outdoor` flags + `lightSchemeIdx` select
   lights as modelled (§4). Confirm animating-light phase does **not** affect the sim-visible set.
4. **Blocking-flag mapping (LOS-FLAG)** — over the resident map objects, histogram `WallFlags` bit usage and
   correlate (by observation) which combination blocks sight vs movement vs both; confirm whether a set
   blocked-bitmask bit ever implies sight-blocking without a wall/object. Bit popcounts/correlations only — no
   field values. (Shared with SA-04 P1 / SA-05 §6.)
5. **Portal/window (LOS-FLAG cont.)** — confirm an open portal is see-through and a window blocks move-not-sight
   (T-LOS-4/5), by observation.
6. **Fog persistence (LOS-FOG)** — determine whether the **iso-view** explored mask survives save/load (does a
   re-loaded map show previously-explored terrain dim, or re-fogged?); and confirm the **town-map** `.tmf` mask
   persists (SA-17 §5) and that `SAT 113 UnfogTownmap` reveals it. Report yes/no + which save payload carries any
   iso mask (counts/paths only, shared with SA-17 B-070). Resolves §1 layer B / §7.
7. **Hearing (LOS-HEAR)** — measure the hearing radius and confirm it ignores sight-blocking walls (§8).
8. **Stealth gate** — confirm LOS supplies geometry+range+light and the prowl/spot contest is a *separate* roll
   (SA-16), i.e. a prowler inside LOS is not auto-seen. Boolean outcomes only.
9. **UAP check** — confirm UAP/HighRes does not alter the LOS result on an identical scene (vanilla vs UAP),
   consistent with FINDINGS §5 (no LOS `.text` cluster). Agreement boolean.

## 15. Spikes (unknowns + how to resolve) — all under B-072
| ID | Unknown | Method |
|---|---|---|
| LOS-GEOM | Exact LOS geometry: supercover walk vs edge-based wall occlusion vs precomputed per-sector table; the corner/edge rule | §14 check 1 under Proton; tune the port's supercover corner rule until the visible set matches |
| LOS-METRIC | Tile distance metric for range (Chebyshev vs Euclidean-squared) | §14 check 1/2 (max-distance shape) |
| LOS-RANGE | Base sight radius (tiles) in daylight | §14 check 2; feed the co-op fallback (B-051) |
| LOS-LIGHT | Darkness→range relation, `Dark`/`Off`/`Indoor`/`Outdoor` + `lightSchemeIdx` selection, animating-light exclusion from the sim | §14 check 3; `Rules\*.mes` Lighting Schemes (SA-03) |
| LOS-FLAG | Which `WallFlags` bit = "blocks vision"; whether the blocked bitmask alone ever occludes sight; move-vs-sight predicate split (§3) | §14 check 4/5; shared SA-04 P1 / SA-05 §6 |
| LOS-FOG | Whether the iso-view explored mask persists and where; confirm town-map `.tmf` persistence + `UnfogTownmap` (§1 layer B / §7) | §14 check 6; shared SA-17 B-070 |
| LOS-HEAR | Hearing radius + wall-transparency of `ObjCanHearObj` (§8) | §14 check 7 |
| LOS-WALLCHECK | Confirm FINDINGS §3 `wallcheck` is behaviour-only (no on-disk asset) — = SA-05 MS-WALLCHECK / SA-10 TM-WALLCHECK | §14 (no file found in any permissive source; confirm under Proton) |

> **Note for the impl team.** Build the LOS module now from §5 (the contract is firm): a deterministic,
> integer, float-free `can_see(obs, tgt)` over `tile_blocks_sight`/`tile_blocks_move` (one resolver, §3,
> **stop/flag un-modelled `WallFlags` bits** rather than guess — like SA-04 §4 / SA-06 §5), a flat per-tile
> visibility-state grid (§6, no per-tick heap), and the §9 `arc_coop_world.visible` hook so the leash can drop
> the D-040 radius fallback. Unit-test with the §13 synthetic grids today; the *numbers* (sight range, darkness
> penalties) and the *exact original geometry* come from B-072 and are isolated behind `R_base`/`R_eff`/the
> resolver so matching the oracle is a tuning change, not a rewrite — exactly how the ART reader kept file-order
> indices (A6) and the PRO reader kept a wire-type resolver (P1) until byte-truth landed.
