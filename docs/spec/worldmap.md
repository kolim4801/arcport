# SA-18 · World map, travel and random encounters

Facts-only source boundary (LEGAL §3); **Role: spec**. Decision D-067; unresolved
compatibility rules → **B-077**. This document distinguishes recorded facts,
port requirements and a provisional synthetic model. The latter is buildable
for tests but is **not a claim about the original engine**.

## Sources & method

- [FINDINGS](../re/FINDINGS.md) §3 records `WMapUI/WmapRnd`, `map`, `Party`
  and `TimeEvent` module names. §4 records `WorldMap\WorldMap.mes` and Rules
  MES references `WMap_Rnd`, `AntiTeleport`, `MapList`, `BroadCastRules`.
  These names establish subsystem/data references, not record layouts or algorithms.
- [UAP behaviour](uap-behaviour.md) §2–§3 grounds world-map/render UI strings
  in the HighRes patch cluster. This does not prove unchanged travel semantics.
- [Script VM](script-vm.md) §5/§7 records `MarkMapLocation(49)`,
  `GetArea(84)`, `Teleport(44)`, `FadeAndTeleport(102)` and `NewSector(27)`.
  Operand meanings and entry ordering inherit that spec's unverified limits.
- [Terrain/maps](fmt-terrain-map.md) covers local LOCATION coordinates,
  MapList and `map.jmp` (TM-JMP remains open). [Save format](fmt-save.md)
  covers `.tmf`, global payloads and opaque `TimeEvent.dat`/`Anim.dat`.
  Their ArcNET/MIT format provenance is documented there; no external source
  was independently inspected for this task. No ArcNET travel algorithm is claimed.
- [Timing](timing-model.md) supplies the shared integer game clock and
  TimeEvent model; exact travel rates remain unverified under B-071.
- [Player-owned actions](player-owned-actions.md) supplies the authoritative
  port co-op travel rules (D-058), rather than original multiplayer semantics.

No game DATs or saves were inspected. All original-specific field layouts and
behaviour below remain **unverified — byte-truth spike B-077**. No decompiler
output or arcanum-ce source was read. No game text, table contents or game bytes
are reproduced. MES syntax is [SA-03](fmt-mes.md); its textual values do not
acquire a binary integer layout from this document.

## 1. Map/area graph and known-location state

Use distinct logical identifiers for world-map areas and local maps. Do not assume
one area equals one map, or that world-map positions use local tile LOCATION units.
These are port modelling boundaries; the actual mapping is **UNVERIFIED → S18a**.

| Logical state | Provisional representation | Compatibility status |
|---|---|---|
| Area definition | area id, world position, references to local maps/entry points | UNVERIFIED fields/units → S18a |
| Travel connectivity | optional adjacency/route data separate from node positions | explicit edges vs free travel/path drawing UNVERIFIED → S18a |
| Known location | per-area known state, separate from current area | initial set, discovery triggers and selection rules UNVERIFIED → S18b |
| Current party place | current area, local map/location or overland progress | area↔map mapping and overland representation UNVERIFIED → S18a/S18i |
| Town-map exploration | separate per-map fog state; preserve existing `.tmf` via SA-17 | fog unit and reveal triggers UNVERIFIED → S18c |

`MarkMapLocation` supplies the discovery vocabulary; its name alone does not
prove a bit position or whether arrival discovers an area. The synthetic model
uses an idempotent known-set update and permits selection only of known targets.
Both rules are **provisional, UNVERIFIED → S18b**. Unknown coordinates and arbitrary
waypoints must not be rejected as incompatible until S18a/S18b resolve.

## 2. Data boundaries

Load installed tables through SA-01 VFS precedence and SA-03 MES parsing.
Keep raw values intact until their schemas are verified. The following are
logical adapter outputs, **not asserted MES columns or file extensions**:

| Recorded reference | Required adapter responsibility | Unknowns |
|---|---|---|
| `WorldMap\WorldMap.mes` | area definitions and display/selection metadata | all value fields, mapping and routes → S18a |
| Rules `MapList` | local map reference resolution, per SA-10 | world-area relationship → S18a |
| Rules `WMap_Rnd` | encounter table groups, candidates and selection metadata | keys, delimiters, weights, gates, target/spawn encoding → S18e |
| Rules `AntiTeleport` | teleport policy data | key domain and policy direction → S18h |
| Rules `BroadCastRules` | preserve through normal loading | no encounter role inferred from name |

A generic MES parser cannot validate encounter semantics. An unresolved schema
returns an explicit unsupported result without consuming RNG, moving the party
or writing save globals. This port error policy prevents invented compatibility.

## 3. Travel: path, speed and time cost

Provisional states: **local area → selecting → travelling → arrived**, with
**travelling → encounter → travelling** as an interruption/resume path. P1 cancel
and failed transitions have explicit outcomes. Whether cancellation, resumption,
free destinations or a route editor exist in the original is **UNVERIFIED → S18i**.

The test model accepts an injected path with integer segment lengths and a
rational travel rate `num/den` game-minutes per distance unit (`num ≥ 0`, `den ≥ 1`,
both integers). Charge time on the cumulative product: for each travelled length `L`,
`acc = rem + L·num`, charge `floor(acc / den)` minutes and keep `rem = acc mod den`
(so `0 ≤ rem < den`, never negative). `rem` starts at 0 at journey start, is part of
the route state (carried across interruption, encounter suspension, resume and save,
T-WM-9) and is discarded only when the journey ends or is cancelled. Because the
charge is a floor of the running total, splitting a journey cannot change its total
cost (T-WM-2b). Checked wide
integer arithmetic rejects overflow and invalid rates. No Euclidean metric,
shortest-path algorithm, party-speed modifier or real rate is asserted here:
**UNVERIFIED → S18a/S18d**, travel rate jointly B-071/S2b.

Advance time through SA-12's game-time interface only as each segment is travelled;
process due TimeEvents in that model's stable order before continuing. Interrupts
must not advance time for an untravelled remainder. Preserve the timing model's
pause/break behaviour. Local-map simulation, timed effects during accelerated
travel, and same-time arrival/event/encounter ordering are **UNVERIFIED → S18d/S18i**;
fixtures specify their own ordering rather than selecting an original rule.

## 4. Random encounters: structure and roll model

`WmapRnd` and `WMap_Rnd` support an encounter subsystem reference, but do not
establish a weighted distribution. **The entire roll pipeline below is a
provisional synthetic policy, UNVERIFIED → S18e/S18f/S18g**. Support is resolved
**before** the pipeline: if the encounter schema/table source is unresolved, the
whole roll returns `unsupported` before step 1 and consumes no RNG draw.

1. Split the route at configured check boundaries. A boundary is processed once,
   independent of display frames; arrival-boundary checks are policy-controlled.
2. Resolve the table using injected context (supplying the trigger threshold and
   candidate set) and validate it. An unresolved schema returns `unsupported`
   before any draw.
3. Draw a trigger value from an injected deterministic integer stream. The fixture
   uses a uniform draw in [0,100), triggered below the resolved threshold.
4. Filter eligible candidates, sum positive integer weights with overflow checks,
   then draw uniformly in [0,total). Select the first cumulative weight greater
   than the draw. Empty/zero-weight sets select nothing and consume no pick draw.
5. Suspend the remaining route and enter an encounter through the common area
   transition interface. Completion resumes or cancels according to policy.

For a production seeded generator, bounded draws must avoid modulo bias; pin the
algorithm/version, stream ownership and draw order before claiming deterministic
fixtures. Original RNG/seed persistence and sharing with scripts are **UNVERIFIED
→ S18f**. Do not assume SA-06 Random and encounter rolls share a stream.

Encounter map choice vs generation, spawn groups, avoidance/escape prompts,
cooldowns, unique encounters and persistence are **UNVERIFIED → S18e/S18g/S18i**.
No installed candidate ids, weights, names or table contents belong in this spec.

## 5. AntiTeleport behaviour

The Rules reference is confirmed; **deny-list vs allow-list, source vs destination,
map vs area vs region keys, exemptions and error presentation are UNVERIFIED →
S18h**. Its name is insufficient evidence to block every scripted teleport.

Route spell/item teleport and script `Teleport`/`FadeAndTeleport` through an
explicit policy interface with source, destination and cause. The synthetic policy
is a destination-map deny-set. It returns allowed/blocked without side effects;
blocked requests leave position, time and saves unchanged. Ordinary walking and
world travel bypass this synthetic teleport policy. **These are fixture choices,
not confirmed original exceptions**. Unresolved real policy returns unsupported
before mutation; it must not silently treat missing schema as an empty deny-set.

## 6. Entering/leaving areas and saves

Use SA-10 for local map data and jump-point decoding; do not infer a `map.jmp`
layout here. Use SA-17 for per-map payloads, object state and fog preservation.
A port transition stages destination validation/loading before publishing the
new party location. On failure, retain the source state without duplicate hooks.
The successful synthetic transaction is:

1. Preserve source mutations and pending timing state through SA-17 interfaces.
2. Resolve/load the destination map and entry location using SA-10 adapters.
3. Publish one party transition and restore destination state through SA-17/SA-12.
4. Invoke configured discovery/fog/script hooks once in the fixture's stated order.

Everything fallible (destination decode, SA-17 state decode, SA-12 timing-state
validation, hook resolution) happens during staging (steps 1–2). Steps 3–4 operate
only on already-validated data and are **infallible by contract**: there is no
post-publication rollback path; an internal error there is a port bug (abort with a
diagnostic), not a recoverable outcome. T-WM-8 covers a staged-decode failure.

Original commit ordering, placement/formation, discovery-on-entry, `NewSector`
frequency/order, encounter return position and inactive-map timers are
**UNVERIFIED → S18i** (TM-JMP/B-061 and B-070 dependencies). Do not automatically
fire NewSector once per area merely because SA-06 lists that attachment point.

Discovery and encounter history must survive transitions in the logical model.
Their vanilla save payload/offsets, mid-travel save eligibility, route progress and
RNG state storage are **UNVERIFIED → S18b/S18g/S18i, jointly B-070**. Do not assign
them to `data.sav` from names: SA-17 leaves its semantics opaque. Preserve unknown
payloads verbatim; no guessed writes. Co-op flag/slot follow SA-17's port-private
sidecar proposal and its original-engine compatibility caveat.

## 7. Co-op party travel (port requirement)

Per SA-19/D-058, P1 owns world travel. Both see the shared travel UI; P2 cannot
open, navigate, confirm, cancel or close it, and ignored inputs are never queued.
The party transitions together, including P2's assigned companion. Maintain one
travel state, clock and encounter decision path; P2 inputs must not consume rolls.
Either player retains global break; break must not confirm travel as a side effect.
A P2 disconnect follows the existing companion AI/follow rule, without creating a
second journey. These are port requirements, not inferred original network rules.

## 8. VIM1S lean implementation notes

Follow [perf budget](../plan/perf-budget.md): 2 GB device class, RSS target ≤256 MB,
hard cap ≤384 MB, co-op overhead ≤16 MB/≤5% CPU. No measured world-map cost is
claimed. Bound table counts, strings, routes and candidate totals at load time;
flat arrays/bitsets suit the logical state. Sorted arrays give bounded lookup
without claiming every operation is O(1). Do not assume tables are a few KiB.

No per-step allocation, floating-point simulation or map preload. Lazy-load only
the active destination/encounter through existing cache budgets. Long trips process
bounded batches while retaining chronological progress; no dropped events or rolls
to meet a frame deadline. Measure peak memory during staged transitions, when both
map states may coexist. Keep unknown rates/policies injectable; observation may
change the algorithm as well as its constants.

## 9. Implementer acceptance tests

All fixtures are invented and independent of game data. They test the provisional
interfaces and port invariants, **not original-engine parity**. Use areas A/B/C,
local maps 10/20/30, A initially known, route A→B length 30, rate 2 game-minutes/unit,
checks at distances 10/20/30, trigger threshold 25 and candidates X:3/Y:1.
Define a finite seeded fixture stream: seed 1234 resets cursor to zero in the
bounded result tape **[40,12,1,88]**; every draw verifies its requested bound.
This is an explicit test double, not an unspecified production PRNG prediction.
Bounds are [100,100,4,100]. After check 2 triggers, the pick consumes 1, selecting X.

| Test | Expected result |
|---|---|
| T-WM-1 graph/discovery | distinct area/map ids; marking B twice is idempotent; unknown C rejected only under the selected fixture policy |
| T-WM-2 time | no encounters: 30×2 = 60 minutes; equivalent split updates and fractional-rate remainder handling give identical totals |
| T-WM-2b fractional rate | rate 3/2: one update of length 5 charges floor(15/2)=7, rem 1; split 3 then 2 charges 4 (rem 1) then 3 (rem 1) = 7, rem 1 |
| T-WM-3 seeded interruption | check 1 at 20 minutes misses; check 2 at 40 minutes triggers X; stop at distance 20 and 40 minutes, not 60 |
| T-WM-4 resume | remaining distance 10 costs 20 minutes; check 3 draws 88 and misses; arrival total 60, bounds/tape exhausted exactly once |
| T-WM-5 weights | bounded picks 0/1/2/3 yield X/X/X/Y; gated X leaves Y total 1; empty/zero sets consume no pick; overflow returns error |
| T-WM-6 scheduling | injected event at minute 30 fires before check 2 at minute 40; same-time events follow the explicitly selected fixture order |
| T-WM-7 teleport | destination deny-set {30}: teleport to 30 blocked, 20 allowed; walking to 30 allowed under this policy; unsupported real schema causes no mutation |
| T-WM-8 transaction | injected load failure and injected destination-state/hook-resolution failure are both reported during staging and retain the source (no publication, no hooks); successful transition moves whole party once; hooks have exact configured count/order |
| T-WM-9 persistence | mock serializer round-trips known set, route/cursor/remainder and encounter state; opaque vanilla payload unchanged; no claim of known vanilla offsets |
| T-WM-10 co-op | all P2 travel UI inputs ignored without queuing/RNG consumption; P1 transitions once; global break pauses without selecting a target |
| T-WM-11 bounds | invalid ids, negative/overflow lengths, invalid rate, oversized tables and malformed adapter outputs fail before state mutation |
| T-WM-12 determinism | same seed/input/policy replay twice yields identical integer trace; split frame updates and P2 noise preserve it; the trace equals one checked-in synthetic golden trace on **both** x86_64 and arm64 (mandatory: the arm64 VM ctest gate runs it; a missing arm64 run fails the gate, it is not skipped) |

## 10. Observation spikes — B-077

All rows are **UNVERIFIED — byte-truth spike**. Use the user's Mac DATs and a
throwaway save/oracle session; never alter the handheld's original install.
Record counts, field-size histograms, rates and behavioural outcomes only; keep
raw bytes, game strings, coordinates, table ids/contents and screenshots out of git.

| ID | Unknown | Observation / completion evidence |
|---|---|---|
| S18a | WorldMap fields, area↔map cardinality, coordinates, route geometry/edges | MES field-count/type histograms; observe known routes, arbitrary waypoints and path editing; separate syntax evidence from runtime interpretation |
| S18b | initial known set, MarkMapLocation semantics, arrival discovery, selection restrictions and storage | before/after discovery in disposable saves + oracle UI comparison; report changed ranges/sizes, jointly B-070 |
| S18c | town-map fog granularity/reveal | `.tmf` size vs map dimensions and controlled exploration outcomes, jointly B-070 |
| S18d | distance metric, speed modifiers, rate and travel-time event effects | clock deltas on repeated controlled routes, modifier comparisons and timed-effect observations, jointly B-071 |
| S18e | WMap_Rnd grouping/keys/columns, selection/gates, map/spawn model | MES shape histograms plus controlled encounter observations; numeric-looking columns alone do not prove weights |
| S18f | cadence/chance, trigger-vs-selection order, RNG/seed/stream and save replay | repeated same-save journeys with controlled timing; report reproducibility and rate confidence, not guessed seeds from repeatability |
| S18g | cooldowns, one-shot/avoidance rules and persistence | repeated encounters before/after reload, aggregate save-delta ranges, jointly B-070 |
| S18h | AntiTeleport key domain, polarity, source/destination and exemptions | table shape + source×destination×cause matrix across script/spell/item and ordinary travel; counts/outcomes only |
| S18i | leave/entry order, NewSector, formation, cancel/resume, encounters, timers, mid-travel saves | controlled transition/failure/reload observations; align TM-JMP/B-061 and B-070; distinguish observed order from port transaction safety |

Fold facts back with source/method and retain unresolved rows explicitly. Until
then the synthetic policies remain replaceable and do not authorize invented
world-map schemas or vanilla save writes.
