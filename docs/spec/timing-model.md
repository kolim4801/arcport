# SA-12 · Timing model: fixed-ms clock, game-time, TimeEvent queue, scroll/anim cadence

Facts-only spec (LEGAL §3) for **SA-12 / spike S2 (B-071)**. The impl team builds the port's timing
layer from this doc + the permissive sources below + the port's own B-008 clock; it never reads
decompiler output, `gamedata/rea/`, or arcanum-ce source.

This doc pins **how time flows in the engine** so later milestones (co-op leash SA-13/B-051, combat
SA-08, save SA-17, worldmap SA-18, scripts SA-06) share one model: a single integer-millisecond clock
derived from `timeGetTime`, a game calendar advanced off that clock, a priority **TimeEvent** queue
that schedules deferred game events, and the scroll/animation cadences. It also maps the port's
existing B-008 fixed-ms clock onto the original's behaviour and lists what is still unverified.

**Sources & method**
- **Observation of the user's binary** (Art. 5(3), facts — FINDINGS §2/§3/§4/§8):
  - FINDINGS §2: `Arcanum.exe` imports **WINMM** `timeGetTime`, `timeBeginPeriod`, `timeEndPeriod`
    — the ms game clock. No other time import is used for the sim.
  - FINDINGS §3: engine modules include **`Anim`**, **`AnimFX`**, **`TimeEvent`**, **`Combat`**,
    **`Intgame`** (hotkeys, **clock**, spell maintain), **`WMapUI/WmapRnd`**.
  - FINDINGS §4: per-map save state **`Save\Current\maps\%s\Anim.dat`** and
    **`Save\Current\maps\%s\TimeEvent.dat`** — the on-disk persistence of the anim + TimeEvent state.
  - FINDINGS §8: WINMM `timeBeginPeriod` + `timeGetTime` → ms clock; the **TimeEvent** system
    schedules game events; scroll speed from HighRes **`ScrollFPS 60` / `ScrollDist 30`**.
  - `docs/spec/uap-behaviour.md` §4 (B-063, grounded): the startup/config function `0x401000`
    references the config switch strings **`scrollfps`**, **`scrolldist`**, **`animcatchup`**
    (anim catch-up), `fullscreen`, `doublebuffer`; the UI-layout cluster references
    **`intgame_clock_refresh`** (the on-screen in-game clock widget).
- **Cross-reference — SA-06 script VM** (`docs/spec/script-vm.md`): the opcodes that read or drive
  time pin the game-time granularity and the script↔TimeEvent link:
  `GetDaySinceStartup(96)`, `GetHoursSinceStartup(105)`, `GetCurrentHour(97)`, `GetCurrentMinute(98)`
  (game calendar is **day / hour / minute**); `CallScriptIn(54)` = call a script **after a delay**
  (a TimeEvent), `CallScriptAt(55)`, `RemoveScriptCall(125)` = cancel a pending call;
  `GetScrollDistance(90)` reads the scroll distance.
- **Permissive format docs** (facts only, no code copied): **ArcNET** (MIT) carries no timing runtime,
  but its save/anim readers corroborate the per-map `Anim.dat`/`TimeEvent.dat` split. The Troika
  sibling engine **ToEE** (OpenTemple, no licence → **facts only, no code**) is built on the same TIG
  library era and documents a **typed priority TimeEvent queue**; it is used here only as structural
  corroboration, and every Arcanum-specific value below is still marked unverified.
- **Not observed here:** the exact logic-tick length, the TimeEvent **type enumeration** and their
  per-type fields, the game-time↔real-time rate (how many in-game minutes per real second), the
  `ScrollFPS`/`ScrollDist` units, and the `TimeEvent.dat`/`Anim.dat` byte layout are **not** readable
  on this box (no save/observation capture here). Every such claim is **UNVERIFIED → B-071** (spike
  S2) and is called out inline. All integers little-endian; ms = milliseconds.

---

## 1. The real-time clock basis (`timeGetTime`)

The engine's single source of truth for wall time is the Windows multimedia timer:

- At startup the engine calls **`timeBeginPeriod(1)`** to request **1 ms** timer resolution, reads
  wall time with **`timeGetTime()`** (a `DWORD` of milliseconds since Windows start, wraps at ~49.7
  days), and calls **`timeEndPeriod`** on shutdown. (FINDINGS §2/§8.) The millisecond grain and the
  `timeBeginPeriod(1)` request are the facts; that the argument is exactly `1` is **[G]** from the
  import set + the 1-ms-class cadence, treat the precise value as **UNVERIFIED → B-071** if it ever
  matters for a sub-ms claim.
- **Logic is driven off this clock, not off vsync** (D-007): the game samples `timeGetTime`, computes
  how much real time has elapsed since the last update, and advances the simulation in fixed steps.
  The display refresh is a separate concern (§6, §7). This is the central parity requirement — the
  sim must run at the same wall rate as the original regardless of the monitor's refresh.
- **Wrap handling:** `timeGetTime` wraps after ~49.7 days of uptime. Deltas must be computed in
  unsigned 32-bit arithmetic so a wrap yields the correct small positive delta, never a ~49-day jump.
  (The port side-steps this with a 64-bit monotonic source — §8.)

**UNVERIFIED (→ B-071):** the exact **logic-tick length** (the fixed step the sim advances per update)
and whether the engine uses a fixed step at all vs a variable delta clamped to a max. The port
currently uses a **placeholder 100 Hz / 10 ms** fixed tick (B-008, `ARC_LOGIC_TICK_MS`); confirm the
real value under Proton (spike S2). A fixed integer step is required for determinism (D-025/D-026)
regardless of the original's exact number — see §8.

---

## 2. Game-time vs real-time

The engine tracks **two distinct times**:

| Time | Unit | Driven by | Read by | Persisted |
|---|---|---|---|---|
| **Real time** | ms (`timeGetTime`) | the OS clock (§1) | the frame/update loop, scroll & anim cadence | no (recomputed from the OS each run) |
| **Game time** | **day / hour / minute** (in-game calendar) | accumulated from real time while the sim runs | the in-game clock widget (`intgame_clock_refresh`), scripts (`GetCurrentHour/Minute`, `GetDaySinceStartup/GetHoursSinceStartup`), NPC schedules (`SetDayStandpoint`/`SetNightStandpoint`), day/night lighting, world-map travel | **yes** (save) |

- **Granularity is minute-level.** SA-06 exposes `GetCurrentHour(97)`, `GetCurrentMinute(98)`,
  `GetHoursSinceStartup(105)`, `GetDaySinceStartup(96)` — so the game calendar is day/hour/minute and
  scripts/schedules key on it. (Facts: the opcode *names*; the storage width and epoch are
  **UNVERIFIED → B-071**.)
- **Game time advances only while the sim is "live."** It is paused when the game is paused, in most
  menus, during the break (co-op/TB, §7), and on the world map it advances at a different (fast-travel)
  rate. The precise coupling — **how many in-game minutes elapse per real second during normal
  real-time play**, and the world-map travel rate — is **UNVERIFIED → B-071** (spike S2, measured by
  watching the clock widget advance under Proton).
- **Day/night** (lighting schemes, `Daytime` condition SCT 1, day/night standpoints) is a function of
  game time, not real time. The boundary hours are rules/data, not a timing fact (SA-09/SA-16).
- **Determinism:** game-time-reading opcodes (`GetCurrentHour`, …) and delays (`CallScriptIn`) must
  read this **simulated** game clock, never wall time directly, so a replayed input script yields an
  identical trace (D-025/D-026, SA-06 §11). The script VM is on the logic path.

---

## 3. The TimeEvent queue

The **`TimeEvent`** module (FINDINGS §3/§8) is the engine's scheduler for **deferred game events** —
"run this at game-time T" / "run this after Δ". It is the mechanism behind spell durations, delayed
script calls, scheduled AI/standpoint changes, ambient fades, poison/heal-over-time, monster
generation, and similar. The queue model below is the structure; the **type list and per-type fields
are UNVERIFIED → B-071**.

### 3.1 Model (structure)
- A TimeEvent is a record carrying at least: a **fire time** (a game-time stamp — day/hour/minute, or
  an absolute ms, §2), a **type/kind** tag selecting the handler, and **type-specific payload**
  (object reference(s), ids, counters). (Structure corroborated by the ToEE sibling engine, facts
  only; Arcanum field sizes **UNVERIFIED → B-071**.)
- Events are held in a **priority queue ordered by fire time** (earliest first). Each sim update
  (§7), the engine pops and dispatches every event whose fire time ≤ the current game time, in
  fire-time order, then continues the tick. An event's handler may enqueue further events. In the port,
  **every event shares one queue keyed on a single canonical integer game-time value** (the simulated
  clock's integer unit, §8); a day/hour/minute fire time is converted to that key through the game-time
  module (§2) so script-scheduled and calendar-scheduled events order on the same scale. The *rate and
  epoch* of that conversion stay config (**UNVERIFIED → B-071**); only the port's key *type* is fixed
  here.
- **Scope:** some events are **map-local** (tied to objects/animations on the current map — persisted
  in that map's `TimeEvent.dat`, §5) and some are **global** (persist across maps — world-map
  encounters, global timers). The split is **UNVERIFIED → B-071**; the per-map `TimeEvent.dat`
  filename (FINDINGS §4) is firm evidence that at least a map-local partition exists.

### 3.2 Event kinds (UNVERIFIED enumeration → B-071)
No verified type enumeration is observable here. The categories below are **inferred** from the
engine module names (FINDINGS §3) and the SA-06 opcodes that schedule them; treat the list as a
checklist for the spike, **not** a pinned enum. The spike (B-071) dumps the real type table.

| Inferred kind | Evidence (module / opcode) | Notes |
|---|---|---|
| **Script call (delayed)** | SA-06 `CallScriptIn(54)`; `RemoveScriptCall(125)` cancels one | a pending script call *is* a TimeEvent; cancel = remove from queue (`CallScriptAt(55)` is a location call, not a delay) |
| **Animation / AnimFX step** | `Anim` / `AnimFX` modules; `Anim.dat` (FINDINGS §3/§4) | frame advance / effect lifetime; see §6 |
| **Spell / effect duration** | SA-06 `AddEffect`/`RemoveEffect`, `CastSpell`, maintained spells (Intgame "spell maintain") | timed expiry of a status/body spell |
| **Poison / heal-over-time** | SA-06 `HealHp`/`HealPoison`/`Damage` | periodic tick effects |
| **AI / standpoint / schedule** | SA-06 `SetDay/NightStandpoint`; NPC schedules key on game time (§2) | time-of-day behaviour changes |
| **Fade / cutscene / slide** | SA-06 `Fade`, `FadeAndTeleport`, `QueueSlide` | timed presentation transitions |
| **Monster generation** | SA-06 `ToggleMonsterGenerator`; `MonstergenDisabled` cond | periodic spawn timers |
| **World-map / random encounter** | `WmapRnd` module; `AntiTeleport` (Rules) | global timers while travelling |

All eight rows are **UNVERIFIED → B-071** as to whether they are distinct TimeEvent types, share a
type, or are handled outside the queue. The **count, numeric type ids, field layout, and ordering
tie-breaker** (how two events with the same fire time are ordered — insertion order? type priority?)
are the spike's primary outputs.

### 3.3 Cancellation & identity
- `RemoveScriptCall(125)` (SA-06) cancels a pending delayed script call, so TimeEvents are
  **addressable/removable** before they fire — the queue supports targeted removal (by object, by
  type, or by a handle), not just pop-front. The addressing key is **UNVERIFIED → B-071**.
- Destroying/teleporting an object presumably invalidates its map-local events; the exact rule
  (events removed, or skipped-when-fired against a dead object) is **UNVERIFIED → B-071**.

---

## 4. Ordering & determinism rules

Parity requires the TimeEvent dispatch to be **deterministic** for the same input script (D-025):

1. **Fire-time order, earliest first.** All events with fire time ≤ now are dispatched this tick.
2. **Stable tie-break.** Events sharing a fire time must dispatch in a fixed, reproducible order. The
   original's tie-break (insertion order / type priority / object id) is **UNVERIFIED → B-071**; the
   port must pick one and record it so x86_64 and aarch64 agree (and ideally match the original once
   the spike lands).
3. **Integer time only.** Fire times and the clock are integer ms / integer calendar units — no float
   on the sim path (D-026), so comparisons and ordering are bit-identical across arches.
4. **No wall-time reads inside handlers.** Handlers read the simulated clock (§2), never
   `timeGetTime` directly, so a replay reproduces the same firing sequence.
5. **Re-entrancy.** A handler that enqueues a new event whose fire time is ≤ now must be processed in
   the same tick in a bounded way (cap the drain per tick to avoid an infinite enqueue loop stalling
   the 16.6 ms budget, §9). Any still-due events beyond the per-tick node budget **remain queued and
   dispatch on the next tick(s)** — they are never dropped, so no event is lost and the queue drains
   deterministically across ticks. The original's behaviour (same-tick vs next-tick for just-enqueued
   events) is **UNVERIFIED → B-071**.

---

## 5. Persistence (link to saves, SA-17)

The timing state is part of the save, split per map:

- **`Save\Current\maps\%s\TimeEvent.dat`** (FINDINGS §4) — the serialized map-local TimeEvent queue
  for map `%s`: the pending events (fire time + type + payload) that belong to that map.
- **`Save\Current\maps\%s\Anim.dat`** (FINDINGS §4) — the serialized animation state for that map
  (which objects are mid-animation, at what phase; §6).
- **Game time itself** (current day/hour/minute, §2) is part of the global save state (GSI/TFAF/TFAI,
  SA-17), not the per-map files.
- On **map load**, the map's `TimeEvent.dat`/`Anim.dat` are read and merged into the live queue. Any
  conversion of the stored fire times uses whatever encoding SA-17/B-071 defines (absolute vs relative
  is UNVERIFIED, see below), so a reloaded save resumes pending events correctly. Global events ride in
  the global save.

**UNVERIFIED → B-071 / handed to SA-17:** the **byte layout** of `TimeEvent.dat` and `Anim.dat`, how
fire times are stored (absolute game-time vs relative), and exactly which events are map-local vs
global. SA-12 pins only that these files exist and hold the timing/anim state; the on-disk format is
SA-17's (fmt-save.md, spike S3/B-034) and the type semantics are B-071's. The two specs cross-link
here.

---

## 6. Animation cadence

- Animations advance on their **own cadence**, driven by TimeEvents (§3) off the ms clock, **not**
  tied to the display refresh — so a 60 Hz and a 144 Hz display show the same animation speed (the
  parity requirement, D-007).
- Each animation has a **frame rate / per-frame duration**; `AnimFX` handles timed visual effects
  (spell eyecandy, `PlaySpellEyeCandy`/`PlayScriptEyeCandy` SA-06). The ART format (SA-02
  `fmt-art.md`) carries per-frame data and the engine uses **all 8 rotations, no mirror synthesis**
  (SA-21 §8); SA-12 governs *when* frames advance, SA-02 governs *what* each frame is.
- The parity harness measures animation cadence as **ms between frames of a known looping anim**,
  tolerance **±1 frame over a loop** (parity.md; oracle-vs-engine anim-fps ±5 %, B-055). The
  `anim-loop` oracle scenario watches one looping anim ~6 s.
- **`animcatchup`** config switch (uap-behaviour.md §4): controls whether animations **catch up**
  (skip frames) after a stall to stay on their time budget, vs play every frame. Default and exact
  behaviour **UNVERIFIED → B-071**.

**UNVERIFIED → B-071:** the per-anim frame rate(s) (is there a global anim FPS, or per-ART rates?),
the catch-up rule, and whether idle anims are phase-randomized (the render-diff parity scene is chosen
with **no RNG anim phase**, parity.md §render — so this matters for test design).

---

## 7. Real-time vs turn-based time flow

Arcanum mixes **real-time (RT)** and **turn-based (TB)** play; the clock underneath is the same ms
clock, but game time and action resolution differ:

- **Real-time:** game time advances continuously (§2) off the ms clock; the TimeEvent queue drains
  by fire time each tick; combat, movement and scripts resolve as their events fire. This is the
  default mode of play.
- **Turn-based:** entered automatically in combat (or forced). Game-time advance is **gated by
  turns** — within a creature's turn, action resolution is driven by **action points (AP)**, and the
  wall clock mainly paces presentation/animation, not the passage of game minutes. End-of-turn /
  sub-turn transitions are TimeEvent/Combat events. The UAP turn-based-combat cluster
  (`Combat__combat_turn_based_add/begin/subturn/next`, `TB_Start`/`TB_End`/`SubTurn`,
  uap-behaviour.md §5) names these transitions. The **AP↔game-time and AP↔ms mapping is a combat-rules
  fact → SA-08** (combat.md); SA-12 only states that TB suspends the continuous game-time advance.
- **The break (co-op / pause):** when the game is paused or a co-op/TB **break** is active (D-012),
  both the sim and game-time advance are **suspended** — the ms clock (the monotonic source) keeps
  running. On resume, the elapsed real time folds into the sim **only up to the §8 clamp** (a bounded
  catch-up), so a long break is never applied as a giant game-time jump. The co-op leash (D-040/B-040)
  and SA-13 build on "the sim is paused during a break."
- **Parity (parity.md):** TB parity = **identical logic-tick count per AP action / end-turn**
  (wall-ms ±1 capture frame); RT-combat parity = **identical tick count to resolve a scripted
  exchange**. Logic timing is exact in ticks (D-025); the only tolerance is capture jitter.

**UNVERIFIED → B-071 (+ SA-08):** the RT↔TB transition triggers and timing, the AP↔time mapping, and
whether game-time advances at all during a TB turn. SA-12 reserves the clock behaviour; the combat
numbers are SA-08.

---

## 8. Port mapping: B-008 fixed-ms clock → this model

The port already has the clock primitive (B-008, `src/core/clock.{c,h}`, merged on m2/harness). SA-12
says how it must be wired to reproduce the model above:

| Original | Port mechanism (B-008) | Note |
|---|---|---|
| `timeGetTime` ms wall clock, `timeBeginPeriod(1)` | **injected ms source** `arc_time_fn`; real build = `arc_time_monotonic_ms` (`clock_gettime(CLOCK_MONOTONIC)`), or **`SDL_GetTicks64()`** (SDL ≥ 2.0.18) | source must be **64-bit monotonic → no 49.7-day wrap** (§1); the 32-bit `SDL_GetTicks()` wraps at ~49 days and is **not** used; backwards readings ignored (`arc_clock_advance`) |
| logic driven off the ms clock, not vsync (D-007) | `arc_clock_advance()` folds elapsed real ms into **whole fixed ticks**; sim runs `due` ticks/update | tick length `tick_ms` = `ARC_LOGIC_TICK_MS` (**placeholder 10 ms / 100 Hz** — set to the real value once B-071 confirms it) |
| display refresh separate from sim | `ARC_PRESENT_HZ` (60) + `arc_clock_frame_deadline(base, frame, hz)` (index-based, drift-free) | present pacing decoupled from logic tick (D-006) |
| game calendar (day/hour/minute, §2) | **derive from `sim_ms`** (accumulated simulated ms) via a game-time module (to build) | must be integer; advances only while ticks run (paused ⇒ no advance) |
| TimeEvent queue (§3) | **to build** on top of `arc_clock`: an integer-keyed priority queue drained each tick by `sim_ms`/game-time | stable tie-break recorded (§4); no per-tick heap (§9) |
| break/pause suspends sim (§7) | simply **stop calling `arc_clock_advance`** (or don't run ticks) while paused | the monotonic source keeps running; on resume, elapsed real time folds in but is **capped** so a long pause isn't retro-applied — see below |
| scroll/anim cadence (§6, §9) | TimeEvents + the present loop; integer px/tick for scroll | parity measured by `--trace` + `tools/parity-compare` |

- **Save/load time origin:** the persisted origin is **game time** (the saved day/hour/minute, §2/§5),
  **not** `sim_ms`. `arc_clock_init()` starts `sim_ms` at 0 every run; `sim_ms` is a *within-run*
  accumulator and is **never** saved or restored. On load, the game-time module **seeds its base from
  the saved calendar** so that `game_time = saved_base + f(sim_ms)` — the derived day/hour/minute
  resumes at the saved value even though `sim_ms` restarted at 0 (a process restart must not restart
  the calendar at zero). Pending TimeEvents loaded from `TimeEvent.dat` (§5) are **rebased onto the
  live game-time key** (§3.1): whatever on-disk encoding SA-17/B-071 picks (absolute game-time vs
  relative), load converts each stored fire time through the same game-time module so a restored event
  compares correctly against the restored clock — never against a zeroed `sim_ms`. This keeps the queue
  key aligned across a save/load and a process restart. (The *stored* encoding is SA-17's, §5; the rule
  fixed here is only that load rebases onto the live game-time key.)
- **Resume after a long pause / stall:** `arc_clock_advance` currently folds *all* elapsed real ms
  into ticks, which after a long pause would run a burst of catch-up ticks. The port must **clamp**
  the per-update elapsed ms to a max (a "max frame time" / spiral-of-death guard) so a pause or a slow
  frame never triggers an unbounded tick burst. The original's equivalent (the `animcatchup` behaviour
  and any sim catch-up cap) is **UNVERIFIED → B-071**; add the clamp regardless (it's a determinism +
  perf safeguard, §9). **Recorded as a B-008 follow-up.**
- **Determinism:** tests inject a **scripted ms source**, so a fixed input script yields a
  bit-identical tick trace (`--trace` CSV `tick,sim_ms,event,value`, integer-only; `trace_determinism`
  ctest). The TimeEvent queue, game-time module and scroll must all be integer so the aarch64 trace
  equals the x86_64 trace (D-026, B-041).
- **The exact tick value is not required for determinism** — any fixed integer step is deterministic.
  It *is* required for **oracle parity** (matching the original's wall rate), which is why B-071/B-003
  must confirm it before the parity sign-off.

---

## 9. VIM1S lean impl notes (per `docs/plan/perf-budget.md`, D-031..D-036)

- **The clock + TimeEvent queue are pure integer work** — no FPU, no per-tick heap (perf-budget CPU
  row: logic tick + software composite < 16.6 ms on one A35 core). Keep the whole timing path
  float-free (D-026).
- **TimeEvent queue = a fixed-capacity integer binary heap** (or a bucketed timer wheel keyed by
  game-minute), pre-allocated, **no malloc per enqueue/dequeue**. Cap the per-tick drain
  (bounded node budget, like the co-op BFS D-040 and the script loop SA-06 §11) so a runaway
  enqueue loop can't blow the 16.6 ms tick.
- **Clamp elapsed ms per update** (§8) — bounds the catch-up burst after a stall; essential on the
  weak in-order A35 where a slow frame is likely.
- **Present pacing is index-based** (`arc_clock_frame_deadline`) — one 960×600 upload + one scaled
  quad per presented frame (D-032), 60 Hz, decoupled from the logic tick. Scrolling moves an integer
  px/tick; the composite is still one dirty-rect upload (B-057).
- **Game-time derivation is O(1)** — compute day/hour/minute from `sim_ms` on demand (or maintain a
  running integer counter), not by iterating events.
- **`timeBeginPeriod(1)` has no port analogue** — `CLOCK_MONOTONIC`/`SDL_GetTicks64()` already give ms
  (or better) resolution on Linux; no timer-resolution call needed.

---

## 10. Implementer acceptance tests (synthetic fixtures — no game data)

Author these against `arc_clock` + the timing modules with a **scripted ms source**; all values
invented, derived only from §1–§8. None needs the game DATs or an oracle capture.

**T-TIME-1 — fixed tick from a scripted clock.** Init `arc_clock` with a scripted source and
`tick_ms=10`. Feed the source `0,10,10,25,100`. Assert `arc_clock_advance` returns the right `due`
count each step (0→0, 10→1, 10→0, 25→1 with 5 ms carried, 100→8), `sim_ms` advances only in whole
10-ms steps, and `ticks` is the running total. (Guards §1/§8: whole-tick advance, carry, no drift.)

**T-TIME-2 — backwards/wrap reading is ignored.** Feed a source that goes `100,90,120`. Assert the
`90` reading contributes **zero** ticks (not a rewind) and the `120` reading advances from `100`.
(Guards §1 monotonicity / wrap safety.)

**T-TIME-3 — long-pause clamp (spiral-of-death guard).** With a max-elapsed clamp of e.g. 100 ms,
feed a single jump of `5000` ms after a pause. Assert the number of catch-up ticks run is **bounded
by the clamp** (≤10 ticks at 10 ms), not 500. (Guards §8 resume behaviour.)

**T-TIME-4 — TimeEvent fire-time ordering.** Enqueue events at fire times `{50, 10, 10, 30}` with
distinct payload ids. Advance game time to 10, 30, 50. Assert: at t=10 the two fire-time-10 events
dispatch **before** anything else, in the recorded stable tie-break order; at t=30 the 30-event; at
t=50 the 50-event; none fires early. (Guards §3/§4 ordering + stable tie-break.)

**T-TIME-5 — cancellation before fire.** Enqueue an event at t=100, then cancel it (by handle/object)
at t=50. Advance past 100. Assert it never dispatches and no out-of-range access occurs. (Guards §3.3
`RemoveScriptCall`-style removal.)

**T-TIME-6 — re-entrant enqueue is bounded.** A handler that, when fired, enqueues another event at
`now` (fire time ≤ now). Assert the per-tick drain is **capped** (handler runs at most the node-budget
times in one tick), that any events left over the cap **stay queued and dispatch on the next tick**
(none dropped), and the sim does not stall. (Guards §4.5 / §9 bounded drain.)

**T-TIME-7 — game-time derivation.** Drive `sim_ms` to a value equivalent to "2 game-days, 3 hours,
15 minutes" under the chosen (placeholder) game-minute-per-sim-ms rate. Assert `GetDaySinceStartup`,
`GetCurrentHour`, `GetCurrentMinute`, `GetHoursSinceStartup` return the expected integers and that the
rate constant is read from config, **not hardcoded** (so B-071's measured rate drops in cleanly).
(Guards §2; the rate itself is UNVERIFIED.)

**T-TIME-8 — pause suspends game time, not the monotonic source.** Run 50 ticks, enter a break for a
scripted-source gap of 2000 ms, resume. Assert game time did **not** advance during the break and
that on resume the clamp (T-TIME-3) prevents a 2000-ms catch-up burst. (Guards §7/§8 break behaviour.)

**T-TIME-9 — scroll px/tick is integer & refresh-independent.** Drive a scroll at the (placeholder)
`ScrollDist`/`ScrollFPS`-derived integer px/tick, present once at 60 Hz and once at 144 Hz (same tick
schedule). Assert the **same px moved per logic tick** at both refresh rates (D-007), integer-only.
(Guards §6/§7; exact px/tick UNVERIFIED → B-071.)

**T-TIME-10 — determinism across runs.** Run the full fixture (T-4..T-8) twice with the same scripted
source and assert a **byte-identical** `--trace` CSV, and (when the arm64 VM is up, B-022/B-041) that
the aarch64 trace equals the x86_64 trace. (Guards D-025/D-026; integer-only timing path.)

**T-TIME-11 — save/load restores the calendar origin.** Drive `sim_ms` to a game time of "day 2,
03:15" (as T-TIME-7) and enqueue a TimeEvent whose fire time is 30 game-minutes out. "Save" the
game-time base + the pending event, then **re-init `arc_clock`** (`sim_ms`→0, simulating a process
restart) and "load": seed the game-time base from the save and rebase the loaded event (§8). Assert
that immediately after load the derived calendar reads **day 2, 03:15** (not day 0), that the restored
event still fires exactly 30 game-minutes later (neither early against a zeroed `sim_ms` nor dropped),
and that the post-load game-time/event/value trace matches the corresponding segment of a run that
never restarted, after rebasing the restarted `sim_ms` origin to the saved position (`sim_ms` itself
restarts at 0 and is not compared raw). (Guards §5/§8 save/load time origin.)

---

## 11. Spikes / open items — all under B-071 (spike S2)

| ID | Unknown | Method / resolves |
|---|---|---|
| **S2a** | **Logic-tick length** (the fixed step, if fixed) and the RT update model | Observe under Proton: log `timeGetTime` sampling cadence + sim advance vs the clock (B-003/B-055); replaces the placeholder 10 ms / 100 Hz (§1/§8) |
| **S2b** | **Game-time ↔ real-time rate** (in-game minutes per real second; world-map travel rate) | Watch the in-game clock widget advance over a measured wall interval under Proton; derive the integer rate (§2) |
| **S2c** | **TimeEvent type enumeration** + per-type fields + map-local vs global split | Observe/aggregate (where safe) the TimeEvent handlers; corroborate structure vs the ToEE sibling engine (facts only); replaces the §3.2 inferred list |
| **S2d** | **Queue tie-break** for equal fire times + re-entrancy (same-tick vs next-tick) | Scripted repeated events under observation; pin the deterministic order (§4) |
| **S2e** | **`TimeEvent.dat` / `Anim.dat` byte layout** + absolute-vs-relative fire times | Jointly with **SA-17** (fmt-save.md, spike S3/B-034) on the user's Mac saves; aggregate only, no bytes in git (§5) |
| **S2f** | **`ScrollFPS` / `ScrollDist` units + px/tick**; `animcatchup` default/behaviour; per-anim frame rate | Measure scroll px/s + anim ms/frame under Proton via the oracle scenarios `scroll-test`/`anim-loop` (B-055); feeds parity.md tolerances (§6) |
| **S2g** | **RT↔TB transition timing & AP↔time mapping** | Hand to **SA-08** (combat.md); SA-12 reserves only the clock behaviour (§7) |

**Discipline (same as SA-06/SA-04):** build the clock + TimeEvent queue now from §1–§8 (the clock
primitive is firm, B-008); keep the **numeric timing rates** (tick length, game-time rate, scroll
px/tick, anim rate) as **config constants read at startup**, not literals, so B-071's measured values
drop in without an algorithm change (the enum, tie-break, `*.dat` layout and RT↔TB/AP mapping are code
and persistence contracts, not runtime config) — mirrors T-UAP-6 "rules from data, not hardcoded".
Treat an unknown TimeEvent type as a **bounded,
logged stop**, never a guess (SA-06 §5 fail-safe).

> **Note for the impl team.** The timing path is a **determinism-critical, float-free, no-per-tick-heap
> integer path** (D-025/D-026, perf-budget CPU row). Wire the TimeEvent queue and game-time module on
> top of the existing `arc_clock` (B-008); add the long-pause clamp (§8) as a B-008 follow-up; and keep
> every original-specific number (tick length, game-minute rate, scroll px/tick, anim rate) behind a
> config constant until B-071/B-003 confirms it. Exact oracle parity of these numbers is the sign-off
> gate (B-003/B-055), not a precondition for building the layer.

## 12. Decision recorded
**D-061** — SA-12 fixes the port's timing model: a **single injected integer-millisecond clock**
(B-008, `timeGetTime`-equivalent, 64-bit monotonic so no 49.7-day wrap) drives a **fixed-step logic
tick decoupled from display refresh** (D-006/D-007); **game time** (day/hour/minute) is derived from
accumulated simulated ms and advances only while the sim runs; the **persisted time origin is game
time, not `sim_ms`** (which restarts at 0 each run) — on load the game-time base is seeded from the
save and pending TimeEvents are **rebased onto the live game-time key**, so a process restart never
restarts the calendar at zero; a **priority TimeEvent queue** keyed by
fire time, drained each tick with a **stable tie-break**, schedules deferred game events and persists
per map (`TimeEvent.dat`/`Anim.dat`, SA-17); scroll/animation cadence runs off the clock (not vsync)
with `ScrollFPS`/`ScrollDist`/`animcatchup` as config; and RT vs TB run on the same ms clock but
differ in *game-time advance* — SA-12 only states that TB **suspends the continuous** game-time
advance, while whether/how game time advances during a turn and the AP↔time mapping stay unverified
(→ SA-08/B-071). The whole path is **integer-only / float-free /
no-per-tick-heap** for cross-arch determinism (D-025/D-026) and the VIM1S budget (D-031..D-036). The
exact logic-tick length, game-time↔real-time rate, TimeEvent type enumeration, queue tie-break, scroll
px/tick + anim rate, the `*.dat` byte layout, and the RT↔TB/AP mapping are **UNVERIFIED → spike S2
(B-071)** (AP↔time → SA-08; `*.dat` layout → SA-17); the **numeric timing rates** among these (tick
length, game-time rate, scroll px/tick, anim rate) are config constants read at startup, not literals,
so the measured values drop in without an algorithm change. Role: spec. Facts only;
no game bytes/text, no decompiler pseudo-code (LEGAL §3). · (Numbered **D-061** per the ID reserved
for this task.)
