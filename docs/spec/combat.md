# SA-08 · Combat: real-time + turn-based rules, action points, to-hit/damage

Facts-only spec (LEGAL §3) for **SA-08** and the M5 combat milestone. This is a **behaviour contract**,
not an on-disk file format — combat is a runtime subsystem (FINDINGS §3 `Combat`), so like
`los-visibility.md` (SA-13) and `timing-model.md` (SA-12) it pins the *model* (modes, action points,
turn order, to-hit/damage flow, fatigue, death) and wires it to **already-specified data** (object
fields in `fmt-pro.md` SA-04, rules tables in `Rules\*.mes`, the clock in SA-12, the script hooks in
SA-06). The impl team builds the combat core from this doc; it never reads decompiler output,
`gamedata/rea/`, or arcanum-ce source.

Combat is almost entirely **unobserved numbers and rules** on this box (no running oracle, no game
data here). Every concrete value — AP pool, AP costs, to-hit formula, damage dice, resistance maths,
crit thresholds, fatigue rates, the AP↔time link — is **UNVERIFIED** and tagged with a **named
observation** (`CB-*`), all under the single follow-up spike **B-079**. The firm facts are: that these
subsystems exist, the engine/opcode/attachment-point *names* that reference them, and the structural
model they imply.

**Sources & method**
- **Observation of the user's binary** (Art. 5(3), facts — FINDINGS §3/§4/§5/§5.1):
  - FINDINGS §3: engine modules **`Combat`**, **`Party`**, **`MagicTech`**, **`Item`**, **`TRAP`**,
    **`player`**, plus the UI module **`combat_ui`** and **`Intgame`** (hotkeys, clock, spell maintain).
  - FINDINGS §5.1 + `uap-behaviour.md §5` (B-063, **grounded** — the engine's own identifier strings,
    facts only): the turn-based-combat/party code cluster `0x4B4000–0x4B9E00` references
    **`Combat__combat_turn_based_add/begin/subturn/next`**, **`turn_based`**, **`auto_attack`**,
    **`auto_switch`**, **`TB_Start`/`TB_End`/`SubTurn`**, **`Whos_Turn_Set`**, **`combat_taunts`**, and
    **`Party__read_table_size`**. These names establish that the modes, sub-turns, a turn-owner
    selector, and auto-attack/auto-switch *exist*; they do **not** establish any number or formula.
  - FINDINGS §4: `Rules\*.mes` tables including **`xp_critter`**, **`xp_quest`** (combat/kill XP),
    `magictech`/`spelllist` (SA-09), `AutoEquip`, and the diagnostic refs the proto loader carries.
- **Cross-reference — SA-06 script VM** (`docs/spec/script-vm.md`): the opcode **names** (facts) that
  read or drive combat pin the model's surface (effects are SA-06-`UNVERIFIED`, B-062):
  conditions `ObjIsInCombat(31)`, `ObjIsDead(22)`, `ObjIsInvulnerable(30)`, `ObjHasSurrendered(25)`,
  `ObjWithinRange(34)`, `ObjCanSeeObj(28)`; actions `Attack(36)`, `ActionStopAttacking(109)`,
  `Damage(60)`, `ApplyUnresistableDamage(138)`, `Kill(58)`, `HealHp(75)`, `HealFatigue(76)`,
  `GetHitPoints(107)`, `GetFatiguePoints(108)`, `GetArmor(32)`, `GetArmorCoverage(111)`, `GetStat(33)`,
  `GetSkill(47)`, `GetWeaponType(70)`, `AddEffect(77)`/`RemoveEffect(78)`, `ActionBecomeProne(93)`,
  `ActionPerformAnimation(62)`, `DistanceBetween(71)`, `ToggleInvulnerability(57)`; and the combat
  **attachment points** (SA-06 §7.1) `Hit(7)`, `Miss(8)`, `Dying(12)`, `EnterCombat(13)`,
  `ExitCombat(14)`, `StartCombat(15)`, `EndCombat(16)`, `Resurrect(18)`, `LeaderKilling(20)`,
  `TakingDamage(23)`, `CritterHits(26)`, `CriticalHit(34)`, `CriticalMiss(35)`.
- **Cross-reference — SA-12 timing** (`docs/spec/timing-model.md §7`): RT and TB run on the **same**
  integer-ms clock; TB **suspends the continuous game-time advance**; TB transitions are Combat/TimeEvent
  events. SA-12 explicitly **reserves the AP↔game-time and AP↔ms mapping to SA-08** (SA-12 §7/§11 S2g).
- **Cross-reference — SA-04 prototypes** (`docs/spec/fmt-pro.md`): the per-object combat numbers (hit
  points, fatigue, stats, weapon/armour fields, damage, AC/coverage) live in the **object property body**
  selected by the SA-04 bitmap + wire-type table — combat *reads* them; it defines no new on-disk format.
  Which `(objectType, bit)` carries each combat field is the SA-04 P1 table (UNVERIFIED, B-067/B-068).
- **Community documentation** (facts only, no code/text copied; same standing as vleon1/Arkanum in
  spec-areas "facts only"): the Arcanum manual / terra-arcanum describe the *shape* of the system — an
  action-point economy shared by RT and TB, a Speed-derived AP pool, a to-hit roll vs a defensive value,
  weapon-damage-minus-resistance, a fatigue pool whose exhaustion knocks a creature out, and critical
  hit/miss tables. **Used only to corroborate structure.** Every number the manual quotes is treated as
  **UNVERIFIED** here (community text is not a parity oracle; the oracle is the original under Proton,
  D-022) and is deferred to B-079.
- **Not observed here:** no combat runs, no AP/damage/to-hit numbers, no `Rules\*.mes` bytes, no save
  state are on this box (`gamedata/` is git-ignored, executables + REA output only). Every value below is
  **unverified — byte-truth/observation spike (B-079)**; §20 lists the Proton/Mac checks and §21 the
  sub-observations. All integers little-endian; ms = milliseconds; AP = action points.

---

## 1. What combat is — two modes over one simulation

Combat is a **runtime state** of the `Combat` module layered over the normal object simulation, not a
separate game. The same creatures, objects, map, LOS (SA-13), clock (SA-12) and scripts (SA-06) are
live; combat adds **action sequencing** (who may act, how much, in what order) and **resolution**
(to-hit → damage → effects → death). It runs in one of two modes:

| Mode | Time flow (SA-12 §7) | Action sequencing | Facts |
|---|---|---|---|
| **Real-time (RT)** | game time advances continuously off the ms clock | each creature acts as its action cadence (AP recharge, §3/§5) allows; many creatures act "simultaneously" interleaved per tick | default mode; the Combat module runs the resolver every tick for creatures whose next action is due |
| **Turn-based (TB)** | continuous game-time advance is **suspended**; wall clock paces presentation only | one creature acts at a time in initiative order (§4); a creature spends a per-turn AP pool, then the turn passes | grounded cluster: `TB_Start`/`TB_End`, `SubTurn`, `Whos_Turn_Set`, `Combat__combat_turn_based_begin/subturn/next` |

Both modes share **one action-point economy** (§3) and **one to-hit/damage resolver** (§6–§9); they
differ only in *when* a creature is allowed to spend AP (continuously in RT, in a bracketed turn in TB).
This is the central design fact that keeps the port's RT and TB behaviour consistent and lets the same
resolver serve both. **Whether RT and TB share the exact same AP economy or TB uses a per-turn refill of
the same pool is `CB-MODE` (UNVERIFIED → B-079).**

---

## 2. RT ↔ TB switching

- **Entry/exit exist and are engine-driven**, grounded by `TB_Start` / `TB_End` /
  `Combat__combat_turn_based_begin` (uap-behaviour.md §5). The player can also toggle turn-based mode
  (an `Intgame` hotkey; `combat_ui`).
- **The triggers are `CB-SWITCH` (UNVERIFIED → B-079).** The inferred model (community-corroborated,
  not observed): combat is *entered* when a hostile act occurs or a hostile creature comes into range/LOS
  (SA-13); mode is RT by default unless the player forces TB, and some situations force TB (e.g. an enemy
  acting while the player is idle). *Exit* occurs when no hostiles remain in range/awareness. The exact
  entry/exit predicate, whether a global "auto-switch to TB" option gates it (the `auto_switch` string,
  §10), and the awareness/range test are UNVERIFIED.
- **The mode switch must preserve in-flight state:** a creature's remaining AP, pending effects
  (§13), and queued TimeEvents (SA-12 §3) carry across the switch; switching does not reset the fight.
  How partial AP is reconciled when passing from RT's continuous recharge to TB's per-turn pool is part
  of `CB-MODE`/`CB-AP` (UNVERIFIED → B-079).
- **Determinism (D-025/D-026):** the switch is a sim event on the logic path. It must be driven by the
  simulated clock/state, never wall time, so a replayed input script produces the same switch points. The
  `auto_switch` behaviour must likewise be a deterministic function of sim state.

---

## 3. Action points (AP) and AP costs

The action-point economy is the spine of combat; it is shared by both modes (§1).

### 3.1 The AP pool
- Each combatant has an **AP pool** — an integer budget of actions available right now. In TB a
  creature receives a pool **at the start of its turn** and spends it down over that turn (§4); unspent
  AP at end of turn is **not** assumed to carry (carry-over rule = `CB-AP`, UNVERIFIED → B-079). In RT the
  pool **recharges over time** (§5) and gates how often the creature may act.
- **Pool size is derived from the creature's Speed** (the derived "speed"/initiative stat from the
  character system, SA-15/SA-09 rules). The derivation (base pool + per-point-of-Speed increment, and any
  caps) is `CB-AP` (UNVERIFIED → B-079). AP is read from object fields (SA-04 body) + Rules tables, not a
  combat-owned format.

### 3.2 AP costs (the action catalog)
Every discrete combat action costs AP. The **catalog of actions exists**; the **costs are `CB-APCOST`
(UNVERIFIED → B-079)**. Inferred catalog (names from the SA-06 action opcodes + combat UI, costs
illustrative/invented, to be measured):

| Action | SA-06 / UI surface | Cost (illustrative — UNVERIFIED) |
|---|---|---|
| Move one tile | `ActionWalkTo(69)` / `ActionRunTo(74)` | per-tile AP (diagonal may differ, `CB-APCOST`) |
| Melee / ranged attack | `Attack(36)`; cadence §5 | per-swing AP; depends on weapon (§5) |
| Reload / ready a weapon | `Item` module | per-weapon AP |
| Use an item | `ActionUseItem(79)` | per-item AP |
| Cast a spell / use a tech | SA-09 `CastSpell(48)` etc. | per-spell AP (SA-09 owns the number) |
| Stand up from prone | `ActionBecomeProne(93)` inverse | AP to recover |
| Change stance / stop attacking | `ActionStopAttacking(109)` | possibly free |

- An action is **allowed only if the creature has ≥ its cost in AP** (RT: recharged enough; TB: pool
  remaining). A move/attack that cannot be fully paid is refused or partially resolved — the partial rule
  is `CB-APCOST` (UNVERIFIED → B-079).
- **AP is integer** and on the sim path: all AP arithmetic is integer, float-free (D-026).
- Costs come from **data** (weapon speed/type in the object body SA-04, movement/action costs in
  `Rules\*.mes` or hardcoded engine constants). The port must keep them as **config/data constants**, not
  literals, so B-079's measured values drop in without an algorithm change (the SA-12/SA-11 discipline).

---

## 4. Initiative and turn order (turn-based)

- **TB resolves one creature at a time** in an **initiative order**, grounded by `Whos_Turn_Set`
  (selects whose turn it is) and `SubTurn` / `Combat__combat_turn_based_subturn`/`next` (advances within
  and between turns). `Party__read_table_size` implies the party roster participates as a group.
- **Initiative is Speed-derived** (the same Speed stat that sizes the AP pool, §3.1). Whether initiative
  is a fixed Speed ordering, a per-round Speed + random roll, or a continuous "sub-turn" tick is
  `CB-INIT` (UNVERIFIED → B-079). The `SubTurn` string suggests the engine subdivides a round into
  sub-turns rather than a single flat pass; the exact scheme is the spike's primary output.
- **Round structure:** a *round* is one pass through all combatants' turns. A creature's turn = receive
  AP pool (§3.1) → spend AP on actions until the pool is exhausted or the creature ends the turn → pass to
  the next in initiative. End-of-turn and end-of-round are TimeEvent/Combat events (SA-12 §7). The
  round-boundary effects (fatigue recovery, effect ticks, regen) are `CB-INIT`/`CB-FATIGUE` (UNVERIFIED).
- **Determinism:** turn order and any initiative roll must use the engine's **seeded integer PRNG**
  (SA-06 §11, `Random(37)`), never `rand()`/wall time, so the TB sequence is bit-identical across runs and
  arches (D-025/D-026). The stable tie-break for equal initiative mirrors the SA-12 §4 TimeEvent tie-break
  requirement and is recorded by the port (value UNVERIFIED → B-079, but the *existence* of a fixed
  tie-break is a port requirement).

---

## 5. Speed and attack cadence

- **Speed gates how fast a creature acts** in both modes. In TB it sizes the AP pool / initiative (§3/§4);
  in RT it sets the **attack cadence** — the minimum sim time between a creature's successive actions.
- **The RT cadence is an AP↔time mapping**, and **SA-12 §7/§11 explicitly hands this mapping to SA-08.**
  The model: an action costs AP (§3.2); in RT, AP recharges at a Speed-derived rate; the next action fires
  when enough AP has recharged. The recharge is scheduled through the **TimeEvent queue** (SA-12 §3) so
  an attack/action becomes "ready" at a deterministic future sim time. **The AP↔ms rate, the per-weapon
  swing time, and whether RT uses AP-recharge or a direct cooldown are `CB-APTIME` (UNVERIFIED → B-079).**
- **Weapon affects cadence:** heavier/slower weapons cost more AP or impose a longer recharge; this is
  read from the weapon object (SA-04 body, weapon type/speed field) via `GetWeaponType(70)`. The per-weapon
  numbers are `CB-APTIME`/`CB-APCOST` (UNVERIFIED → B-079).
- **Parity (parity.md, SA-12 §7):** RT-combat parity = **identical logic-tick count to resolve a
  scripted exchange** (wall-ms ±1 capture frame); TB parity = **identical tick count per AP action /
  end-turn**. Logic timing is exact in ticks (D-025); the only tolerance is capture jitter. So the port's
  AP↔tick mapping, once B-079 pins the rate, must reproduce the original's tick counts exactly.

---

## 6. To-hit model

A single resolver decides whether an attack connects; it runs for both modes and for melee, ranged and
thrown attacks. **The resolver exists and reads known inputs; the formula and all thresholds are
`CB-TOHIT` (UNVERIFIED → B-079).**

### 6.1 Inputs (facts: which data feeds the roll)
- **Attacker:** the relevant combat **skill** (`GetSkill(47)` — melee / bow / throwing per weapon type
  `GetWeaponType(70)`) and governing **stat(s)** (`GetStat(33)` — e.g. Dexterity/Perception class stats,
  SA-15). Blessings/curses/effects modify it (`ObjHasBless`/`ObjHasCurse`, `AddEffect`).
- **Defender:** a **defensive value** derived from the defender's stat(s) and state (prone, §12;
  stealthed/`Prowling(51)`; in/out of LOS, SA-13 `ObjCanSeeObj(28)`), plus situational modifiers.
- **Weapon / situation:** weapon accuracy, range (`ObjWithinRange(34)`/`DistanceBetween(71)`), and
  cover/LOS (SA-13). Being unable to see the target (SA-13 `can_see` = false) should forbid or heavily
  penalise a targeted attack — the exact coupling is `CB-TOHIT` + SA-13 LOS-FLAG (UNVERIFIED).

### 6.2 The roll (structure — numbers UNVERIFIED)
- The engine makes a **seeded integer roll** (SA-06 §11 PRNG) and compares a computed **to-hit chance**
  against it. Whether the roll is a percentile (0–99 vs a hit%), a d20-vs-target, or an opposed
  skill-vs-defence check is `CB-TOHIT` (UNVERIFIED → B-079). The outcome is one of {**miss**, **hit**,
  **critical hit**, **critical miss/fumble**} (§9).
- **Outcome drives attachment points** (SA-06 §7.1): a hit fires `Hit(7)` / `CritterHits(26)` on the
  relevant objects, a miss `Miss(8)`, a critical hit `CriticalHit(34)`, a critical miss `CriticalMiss(35)`,
  and the victim's `TakingDamage(23)` on damage. These bind to-hit outcomes to scripts (§13) and are the
  firmest facts about the outcome set.
- **Integer/float-free & deterministic** (D-026/D-025): the whole roll is integer; the PRNG is the
  seeded engine PRNG so a replay reproduces every hit/miss.

---

## 7. Damage model

On a hit, the resolver computes damage and applies it. **The pipeline exists and reads known inputs; the
arithmetic is `CB-DMG` (UNVERIFIED → B-079).**

### 7.1 Pipeline (structure)
```
hit confirmed (§6)
  → base weapon/attack damage        (weapon object damage field, SA-04 body; or unarmed/natural)
  → + attacker modifiers             (Strength class bonus, blessings, effects — CB-DMG)
  → choose damage type               (weapon's type, §8)
  → apply defender resistance / AC   (armour DR + coverage, resistances by type, §8 — CB-RESIST)
  → apply to the right pool          (hit points, or fatigue for fatigue damage — §11/§12)
  → fire TakingDamage / Dying / death (§12/§13)
```
- **Base damage** is a range (min..max / dice) stored on the weapon object (SA-04 body) or a creature's
  natural attack; `GetWeaponType(70)` selects it. The roll within the range uses the seeded PRNG.
- **Damage reduction** is a combination of **armour value** (`GetArmor(32)`), **armour coverage**
  (`GetArmorCoverage(111)` — the chance/degree a hit lands on a covered location) and **per-type
  resistance** (§8). The order and maths (subtractive DR vs percentage resistance vs both) are `CB-DMG` +
  `CB-RESIST` (UNVERIFIED → B-079).
- **`ApplyUnresistableDamage(138)`** and `Damage(60)` are distinct SA-06 opcode names.
  Their effects, including whether resistance, DR, coverage or AC is bypassed, are **UNVERIFIED →
  CB-RESIST/B-079**, coordinated with B-062. The name alone proves no bypass rule. Synthetic tests
  may configure a DR/resistance bypass; this is a provisional policy, not original behaviour.
- **Integer/float-free & deterministic** throughout (D-026/D-025).

### 7.2 Where the numbers live
Base damage, armour, coverage and resistances are **object/rules data**, not combat-format bytes: they are
SA-04 object-body fields (the P1 wire-type table) and `Rules\*.mes` entries. Combat reads them. The port
keeps provisional *formula policies* in code and *numbers* in data/config (§21). B-079 may require
formula/control-flow changes; loading mod data (§16) does not establish formula parity.

---

## 8. Damage types and resistances

- Arcanum attacks carry a **damage type**, and creatures/armour carry **per-type resistances**. The
  type set and resistance maths are `CB-DMGTYPE` / `CB-RESIST` (UNVERIFIED → B-079). The inferred set
  (community-corroborated, to be confirmed against `Rules\*.mes` and the object body):

  | Inferred type | Notes (UNVERIFIED → B-079) |
  |---|---|
  | **Normal** (physical) | the default weapon/melee type |
  | **Fire** | fire damage; fire resistance |
  | **Electrical** | electrical damage; electrical resistance |
  | **Poison** | poison; applied over time via effects (§13) |
  | **Fatigue** | depletes the fatigue pool, not hit points (§11) — modelled as a damage type routed to the fatigue pool |

  The exact enumeration (count, numeric ids, whether "fatigue" is a type or a separate pipeline, any
  magical/acid/cold types) is the spike's output. Treat an **unknown damage type as a bounded, logged
  stop**, never a guess (SA-06 §5 / SA-04 §4 fail-safe discipline).
- **Resistance** reduces incoming damage of its type. Whether resistance is a percentage, a flat
  subtraction, or a cap, and how it stacks with armour DR, is `CB-RESIST` (UNVERIFIED → B-079). UAP's
  changelog notes creature-resistance and AC/DR-bypass item behaviour (uap-behaviour.md §5) — those are
  **rules data** the port inherits by loading the object/rules tables, not an engine formula change.
- **Resistances/AC are read from object + rules data** (SA-04 body, `Rules\*.mes`), consistent with §7.2.

---

## 9. Critical hits and fumbles

- **Critical hits and critical misses exist** — firmest evidence: the `CriticalHit(34)` and
  `CriticalMiss(35)` attachment points (SA-06 §7.1) and the manual's crit tables. A critical hit does
  extra/located damage or a special effect; a critical miss (fumble) produces a mishap (weapon drop,
  self-injury, fatigue, stumble). **The trigger thresholds and the effect tables are `CB-CRIT` /
  `CB-FUMBLE` (UNVERIFIED → B-079).**
- **Trigger model (structure):** the to-hit roll (§6) yields a crit/fumble band in addition to plain
  hit/miss (e.g. a natural extreme roll, or margin-of-success thresholds). Character skill/level,
  weapon, and a possible "critical hit/miss" chance stat feed it. The exact bands are `CB-CRIT`/`CB-FUMBLE`.
- **Effect tables:** the specific crit-hit and crit-miss result tables (located hits, severed limbs,
  knockdown, weapon damage, dropped weapon, hit self/ally) live in **rules data** (`Rules\*.mes` /
  dedicated crit tables). The port reads them; the entries are UNVERIFIED (B-079). A crit result may fire
  further attachment points (e.g. `Dying(12)` on a lethal crit, `TakingDamage(23)`).
- **Deterministic:** crit/fumble selection uses the seeded engine PRNG (D-025).

---

## 10. Auto-attack and auto-switch

- **`auto_attack`** and **`auto_switch`** are grounded engine strings (FINDINGS §5.1, uap-behaviour.md §5)
  — the engine has an auto-attack behaviour and an auto-switch-to-TB behaviour.
- **Auto-attack (inferred model, behaviour UNVERIFIED → `CB-AUTO`/B-079):** when a creature (the PC under
  a setting, or an NPC/follower under AI) has a valid hostile target in range/LOS and is not otherwise
  ordered, it **repeats its attack** each time its action cadence allows (§5) without a per-swing player
  command. For the PC this is a convenience/option; for NPCs/followers it is the baseline combat AI.
  **Follower/enemy attack selection and target choice are AI → SA-16 (`ai.md`)**; SA-08 pins only that
  auto-attack drives the same §3–§9 resolver on the cadence of §5. The auto-attack toggle/setting and its
  default are `CB-AUTO` (UNVERIFIED → B-079).
- **Auto-switch (inferred, UNVERIFIED → `CB-SWITCH`/B-079):** an option/behaviour that automatically
  enters TB when combat starts (or when the PC would otherwise be acted upon in RT). Whether it is a config
  option, its default, and its precise trigger are part of `CB-SWITCH` (§2).
- Both must be **deterministic** functions of sim state (no wall-time, seeded PRNG) so replays and the two
  co-op clients stay in lockstep (D-025/D-026).

---

## 11. Fatigue

- **Fatigue is a second pool** alongside hit points, read via `GetFatiguePoints(108)` and healed via
  `HealFatigue(76)` (SA-06) — firm evidence it is a distinct, scriptable resource. Fatigue is spent by
  exertion (running, some actions/spells — SA-09 spells cost fatigue) and taken as **fatigue damage**
  (§8), and it **regenerates over time** when not exerting.
- **Exhaustion → unconsciousness, not death:** when a creature's fatigue reaches **0** it falls
  **unconscious** (knocked out), not dead (§12). A fatigue-based attack/spell is the non-lethal "subdue"
  path. **The fatigue pool size, spend rates, regen rate, and the exact 0-fatigue consequence are
  `CB-FATIGUE` (UNVERIFIED → B-079).**
- **Integer & data-driven:** fatigue is an integer pool on an object field (SA-04 body); rates are
  data/config constants, not literals (B-079 drop-in).

---

## 12. Death and unconsciousness

- **Hit points ≤ 0 ⇒ death (or dying).** `GetHitPoints(107)` reads the pool; `Damage(60)` /
  `ApplyUnresistableDamage(138)` / `Kill(58)` reduce or end it; the **`Dying(12)`** attachment point fires
  as a creature dies, and `ObjIsDead(22)` tests the state. Whether there is an intermediate **"dying"
  (unstable, bleeding-out)** state before death, or death is immediate at ≤0 HP, is `CB-DEATH`
  (UNVERIFIED → B-079).
- **Fatigue = 0 ⇒ unconsciousness** (§11), a recoverable knocked-out state distinct from death. The
  unconscious creature leaves the active turn order (§4) until it recovers (fatigue regen) or is
  finished off. The exact recovery rule is `CB-UNCON` (UNVERIFIED → B-079).
- **Invulnerability / surrender:** `ObjIsInvulnerable(30)` + `ToggleInvulnerability(57)` mark a creature
  that cannot be reduced below the death threshold (plot/essential NPCs); `ObjHasSurrendered(25)` is a
  non-death combat-end state. These are firm state *names*; their precise mechanics are `CB-DEATH`
  (UNVERIFIED → B-079).
- **Resurrection:** the `Resurrect(18)` attachment point confirms death is reversible by magic/tech;
  the restored-state rule is SA-09/`CB-DEATH`.
- **Death consequences** (XP award via `xp_critter`, loot/corpse state, follower loss `LeaderKilling(20)`,
  quest/story hooks SA-14) mapping to `Dying(12)`/`EndCombat(16)` is a **CB-HOOKS hypothesis
  (UNVERIFIED → B-079, with B-062)**. Only the attachment-point names/ids are established; recipients
  and dispatch semantics, as well as XP/loot rules and numbers, remain unverified.

---

## 13. Combat state, effects and script hooks

Combat is tightly bound to the SA-06 script VM through **attachment points** (when scripts run) and
**actions/conditions** (what scripts read/do). This section pins the binding (the opcode *effects*
themselves are SA-06-UNVERIFIED, B-062; here we fix *that* they are the combat surface).

- **Combat lifecycle and attack dispatch are UNVERIFIED → CB-HOOKS/B-079 (with B-062).**
  SA-06 §7.1 establishes names/ids, not recipients, order, cancellation semantics or cadence:
  `StartCombat(15)`, `EnterCombat(13)`, `ExitCombat(14)`, `EndCombat(16)`, `Heartbeat(19)`,
  `Hit(7)`, `Miss(8)`, `CritterHits(26)`, `TakingDamage(23)`, `CriticalHit(34)`,
  `CriticalMiss(35)`, `Dying(12)`. Joining/leaving dispatch and continued combat heartbeats
  are hypotheses. Provisional fixture dispatch is defined in §18; no per-tick heartbeat is assumed.
- **Timed effects** (poison, heal-over-time, buffs, maintained spells): `AddEffect(77)`/`RemoveEffect(78)`
  establish opcode names; maintained spells have the `Intgame` "spell maintain" surface. Scheduling
  expiry/ticks on the SA-12 TimeEvent queue and modifying §6–§9 resolver inputs (to-hit, damage,
  resistances, AP) while active are **provisional hypotheses, UNVERIFIED → B-079** (with B-062 and
  SA-09). The effect catalog and its numbers are SA-09 (magick-tech) + `CB-DMG`/`CB-TOHIT`.
  T-CB-7 tests only this synthetic policy until B-079 confirms the behaviour.
- **Scripted combat actions:** `Attack(36)` orders an attack, `ActionStopAttacking(109)` stops,
  `CastSpell(48)`/`CastSpellOn(61)` cast (SA-09), `ActionBecomeProne(93)` goes prone, `CritterFollow(21)`
  /`CritterDisband(22)` manage followers. These let scripts and AI drive the same resolver the UI does.
- **Traps** (`TRAP` module, SA-06 §8 `SF_*` trap flags) deal combat damage on trigger through the same
  damage pipeline (§7) — a trap `Hit`/`Damage` is combat damage with no attacker turn.

---

## 14. Co-op implications (FINDINGS §7, `player-owned-actions.md`, D-012/D-024/D-035/D-040)

Couch co-op is a **single simulation, single camera** (D-035); combat adds only input routing + turn
ownership, no second combat resolver. The rules below follow SA-19 (`player-owned-actions.md`) and the
co-op decisions; they are **port requirements**, not observed original behaviour.

- **Turn ownership (TB):** each creature's turn belongs to **that creature's controlling player** —
  P1 for the PC, **P2 for the companion P1 has assigned** (D-012), AI for everyone else.
  `player-owned-actions.md`: "Movement, attack, skills and items follow the controlled character, subject
  to the visibility leash and turn ownership. … end turn belongs to the character's owner." P2 may act and
  end **only the companion's** turn; P2 cannot act on the PC's turn or any AI turn.
- **The break is shared (D-012):** either player may trigger the global break (pause / enter TB); it keeps
  the existing RT/TB semantics (`player-owned-actions.md`; SA-12 §7 — the break suspends the sim and
  game-time advance, the monotonic clock keeps running). This is the one place P2 has a combat-control
  lever beyond its own companion.
- **Visibility leash during combat (D-024/D-040, SA-13):** P2's companion is clamped to P1's visibility
  set every tick (`arc_coop_world.visible`, SA-13 §9) — a companion cannot be ordered to attack/move to a
  tile P1 cannot see. Combat does not loosen the leash; the catch-up/regroup rules (D-024) still hold. If
  the companion is dragged out of range by combat movement, the leash handles it exactly as in exploration.
- **Story vs tactics split (D-012, SA-19):** combat *tactics* (move/attack/end-turn for the owned
  character) are P2-capable for the companion; combat-adjacent **story** surfaces stay P1-only — any
  **dialogue** that opens mid-combat (`Dialog`, SA-07), quest/journal changes, loot that routes through a
  story UI, and **save** are P1-owned; P2 input there is ignored and **not queued** for after the UI
  closes (`player-owned-actions.md`). Companion XP/level stays under NPC rules (no PC progression for P2).
- **Determinism for two clients:** because both players drive one deterministic sim (seeded PRNG,
  integer AP/damage, D-025/D-026), there is no combat RNG divergence between inputs — the only
  nondeterminism is which player pressed what, already serialised through the one input/sim path.
- The original's TCP multiplayer combat ownership (FINDINGS §7, 14 packet types incl. curse state, quest
  unbotch) is **out of scope** and only informs the "player-owned actions" categorisation (SA-19); it is
  **not** replayed. The complete packet→combat-action mapping is UNVERIFIED (SA-19 spikes, not B-079).

---

## 15. Save / script links

- **Scripts (SA-06):** combat is reached from scripts in both directions — scripts *drive* combat
  (`Attack`, `Damage`, `Kill`, `CastSpell`, `AddEffect`, `HealHp`/`HealFatigue`, `ApplyUnresistableDamage`)
  and combat *fires* scripts (the §13 attachment points). The opcode **effects** are SA-06-UNVERIFIED
  (B-062); SA-08 pins that these are the combat surface. New SCT/SAT opcodes are not assumed (SA-06 §5 stop
  rule).
- **Timing (SA-12):** AP recharge (§5), effect expiry/ticks (§13), end-of-turn/sub-turn transitions (§4)
  and delayed combat script calls (`CallScriptIn(54)`) are all **TimeEvents** on the SA-12 queue, keyed by
  the single integer game-time value. TB **suspends continuous game-time advance** (SA-12 §7); SA-08 owns
  the **AP↔time mapping** SA-12 reserved (`CB-APTIME`, §5). The break suspends the sim (SA-12 §8 clamp).
- **Provisional synthetic TB clock policy (not original behaviour):** start at `game_time_ms=0`;
  after resolving each accepted action, advance by `AP_spent × 100 ms`, then drain due TimeEvents
  in SA-12 stable order before accepting another input. Refused actions advance zero time.
  Voluntary/automatic end-turn advances a fixed 100 ms (unused AP is discarded), then drains due
  events before selecting the next owner; round wrap adds no extra time. A transition needed now
  is enqueued at the current game time, never awaited at an unreachable future time. Use the SA-12
  bounded drain, resuming it before further input if its budget is exhausted. Pauses/breaks advance
  zero time. Thus future-dated effects execute when action/end-turn increments reach their due time.
  Original action/turn/round clock increments and event interleaving are **CB-APTIME/B-079** (B-071).

- **Save state (SA-17):** the locations of HP, fatigue, AP, active effects, combat flags,
  initiative/turn ownership and pending combat events are **UNVERIFIED → CB-SAVE/B-079**,
  coordinated with B-070. `mobile.md`/`mobile.mdy` are candidate object containers, not a proven
  combat-field mapping. In particular, SA-17 §6.3 preserves PC/companion V2 SAR packets verbatim;
  §6.4 preserves `TimeEvent.dat` as opaque Raw data. Do not guess combat-field writes into either.
  Until layout and semantics are observed, preserve unknown payloads byte-for-byte and stop a
  mutated-state save that would require unknown writes. Whether in-combat saving is allowed,
  restores the current turn or resets the round also remains CB-SAVE. Invent no combat save block.
- Combat defines **no new on-disk format**; it reads SA-04 object fields + `Rules\*.mes` and persists
  through SA-17. This keeps the "one object codec" invariant (SA-05 §0) intact.

---

## 16. UAP / HighRes differences

- **Combat rules/numbers are mod data, inherited by correct data loading** — not an engine formula
  change (uap-behaviour.md §6, D-052). UAP's combat-facing changes the player notices (creature
  resistances, item behaviour like a weapon that "bypasses AC and DR", balance tweaks) ride in the
  object/rules data (SA-04 bodies, `Rules\*.mes`), which the port loads as installed (D-008/D-021).
- **UAP does ship a few turn-based-combat *code* fixes** (uap-behaviour.md §5, B-063): the diffed
  `0x4B4–0x4B9` functions touch `Combat__combat_turn_based_*` / `auto_attack` / `auto_switch` /
  `Whos_Turn_Set`. The player-visible effect is the changelog's **combat bug/behaviour corrections**; the
  per-run behaviour is **[?]** (residual **B-066**, non-blocking). The port targets the *fixed*
  behaviour after observation of the UAP engine under Proton (the parity oracle); parity is not yet
  established. It does **not** replay the `.exe` byte-patch.
- **No XP Per Hit** and **Master Educator** are UAP options **forced off** on the handheld (D-008/D-021,
  D-028) — combat XP uses normal `xp_critter` rules. The port matches the handheld.
- **HighRes 1.5** is UI/resolution only (SA-11, `combat_ui` layout at 960×600); it does not change combat
  rules.

---

## 17. VIM1S lean impl notes (per `docs/plan/perf-budget.md`, D-031..D-036)

- **The combat resolver is pure integer/byte work** — AP, to-hit rolls, damage, resistances, fatigue and
  death are all integer, **float-free** (D-026), so x86_64 and aarch64 produce bit-identical results. No
  FPU on the combat path.
- **No per-tick heap.** The resolver runs on the logic tick (RT) or per sub-turn (TB); allocate no heap
  per swing/tick. Per-creature combat state (HP/fatigue/AP/effects) lives in the object record; the
  active-combatant set is a bounded, pre-sized list (`Party__read_table_size` hints at a fixed roster
  table). Cap any per-tick work (e.g. "all due AP-recharge actions this tick") with a **node budget** like
  the co-op BFS (D-040) and the SA-12 TimeEvent drain, so a crowd fight can't blow the 16.6 ms A35 tick.
- **Effects/recharge via the SA-12 TimeEvent queue** (fixed-capacity integer heap, no malloc per
  enqueue, SA-12 §9) — timed combat effects reuse that one queue, they do not add a second timer.
- **Determinism = the seeded engine PRNG** (SA-06 §11) for every roll (to-hit, damage, crit, initiative
  tie-break) — never `rand()`/wall time — so replays and the two co-op clients stay in lockstep (D-025).
- **Numbers are config/data, not literals** (the SA-11/SA-12 discipline): AP pool/costs, to-hit and
  damage formulas' coefficients, resistance values, crit bands, fatigue rates and the AP↔tick rate are read
  at startup from data/rules so B-079's measured numbers can replace them. Behavioural choices use
  the policy/state-machine seams in §21 and may require control-flow changes. Treat an
  **unknown damage type / combat state as a bounded, logged stop**, never a guess (SA-06 §5 fail-safe).

---

## 18. Worked example — one synthetic turn-based exchange decoded by hand

This is an explicit **provisional synthetic policy**, not observed original semantics. All constants
and hook dispatch below are fixture inputs (UNVERIFIED → B-079), independent of game data.

- Initial state: TB, time 0 ms, round 1; PC id 1 (P1), Thug id 2 (AI), adjacent after one
  PC move. HP 20 each, fatigue 10 each; no effects, regen, other creatures or pending events.
  Initiative is fixed PC then Thug; AP refill 5/4, no carry. Move costs 1 AP, swing costs 3 AP;
  insufficient AP refuses the action. Both actors explicitly end their turn after their attack.
- Scripted roll tape: `[50, 0]`, consumed once per accepted attack in input order. No other draws:
  initiative, damage and fumble are fixed. Rolls are integers 0..99: 0..4 crit-miss, 5..24 miss,
  25..94 hit, 95..99 crit-hit. Damage is fixed `max(0, 4 + 2 - DR)` HP (resistance 0);
  Thug DR 2, PC DR 0. Crit-hit doubles that result. Crit-miss deals no damage and drops the
  attacker's weapon; miss deals no damage. No coverage/AC roll or fumble-table draw.
- Fixture hooks: hit dispatches `Hit(7)` then `CritterHits(26)` to attacker, then
  `TakingDamage(23)` to victim before applying damage; crit-hit prefixes `CriticalHit(34)`;
  miss dispatches only `Miss(8)` to attacker; crit-miss dispatches only `CriticalMiss(35)`
  to attacker before dropping its weapon. After lethal damage, dispatch `Dying(12)` to victim.
  No lifecycle hooks or heartbeats are emitted in this already-entered-combat fixture.
  This ordering/recipient policy is **CB-HOOKS**, not a SA-06 fact.
- Use §15's synthetic clock: action resolves first, then time advances and due events drain.
  No scheduled effects exist here; selecting the next owner is an immediate transition at the
  time reached after end-turn. Round wrap refills only the selected creature's AP.

Ordered inputs and complete expected observable event stream (`owner`, `action`, `hook`, `damage`,
`drop`, `clock`, `end`, `round`; no other events or PRNG draws):

```text
owner(PC, AP=5, t=0)
input: PC move
  action(PC, move, AP=4); clock(100)
input: PC attack Thug
  action(PC, attack, AP=1, roll=50, hit)
  hook(Hit, PC); hook(CritterHits, PC); hook(TakingDamage, Thug)
  damage(Thug, HP=16); clock(400)
input: PC end
  end(PC, discard=1); clock(500); owner(Thug, AP=4, t=500)
input: Thug attack PC
  action(Thug, attack, AP=1, roll=0, crit-miss)
  hook(CriticalMiss, Thug); drop(Thug); clock(800)
input: Thug end
  end(Thug, discard=1); clock(900); round(2); owner(PC, AP=5, t=900)
```

Final state: PC HP 20, Thug HP 16; fatigue 10 each; Thug weapon dropped; tape exhausted.
Compare the ordered stream and final state byte-for-byte across runs. These policies make the
fixture reproducible; **none of its flow, hook or numeric choices establishes original parity**.

---

## 19. Implementer acceptance tests (synthetic fixtures — no game data)

Author these against the combat core with a **scripted PRNG + scripted clock** (like the SA-12 tests) and
a mock object/rules host (like the SA-06 VM tests); all values invented, derived only from §3–§13. None
needs the game DATs or an oracle. They lock the **model and determinism**, not original parity.
Hook dispatch, bypass and timing policies are provisional fixture configuration (§18), not verified
SA-06 effects. T-CB-4/5/6/7 use those policies; lifecycle/heartbeat tests must explicitly configure
recipients, order and cadence pending CB-HOOKS. Every numeric threshold is a **config constant**
the test sets, so B-079's measured values drop in without
changing the test's shape.

**T-CB-1 — AP gates actions.** A creature with AP pool `P` and an action costing `C`. Assert: the action
is allowed iff `AP ≥ C`, AP decrements by exactly `C` on success, and an action with `C > AP` is refused
(no negative AP, no partial unless the configured partial rule says so). Integer-only.

**T-CB-2 — TB turn order & sub-turns.** Three combatants with initiative values `{hi, mid, lo}`. Assert:
`Whos_Turn_Set` picks them in initiative order each round, equal initiative breaks by the recorded stable
tie-break, a creature's turn ends when its pool can't pay any action or it ends voluntarily, and the round
wraps (`…_next`) to the top of the order. No wall-time; deterministic across two runs.

**T-CB-3 — RT cadence from AP↔time.** With a scripted clock and a Speed-derived recharge rate (config),
assert a creature's successive attacks fire at the expected **tick counts** (not wall ms), that a slower
weapon (bigger cost/longer recharge) fires less often, and that the schedule is driven through the SA-12
TimeEvent queue. (Guards §5 / `CB-APTIME`; the rate is a config constant.)

**T-CB-4 — to-hit outcome set & determinism.** With a scripted PRNG feeding fixed rolls, assert the
resolver yields exactly {miss, hit, crit-hit, crit-miss} for the configured bands, fires the matching
attachment point (`Miss`/`Hit`+`CritterHits`/`CriticalHit`/`CriticalMiss`) and `TakingDamage` on a
damaging outcome, and that the same seed reproduces the same sequence. (Guards §6/§9; formula is config.)

**T-CB-5 — damage pipeline & resistance.** A hit of base damage `B`, type `Normal`, attacker mod `M`,
defender armour DR `D` and Normal resistance `R` (all config). Assert the applied damage equals the
configured formula's result (integer), that the provisional `ApplyUnresistableDamage` policy ignores `D`/`R`, and that an unknown
damage type is a **bounded logged stop**, not a guess. (Guards §7/§8/`CB-DMG`/`CB-RESIST`.)

**T-CB-6 — fatigue → unconsciousness, HP → death.** Drive a creature's fatigue to 0 via fatigue damage;
assert it becomes **unconscious** (leaves turn order), not dead, and recovers per the configured regen.
Separately drive HP ≤ 0; assert it dies (`Dying(12)` fires, `ObjIsDead` true) unless `Invulnerable`
(`ToggleInvulnerability`) clamps it. (Guards §11/§12/`CB-FATIGUE`/`CB-DEATH`/`CB-UNCON`.)

**T-CB-7 — synthetic timed-effect policy (fixture-only until B-079 confirms behaviour).** `AddEffect` a timed poison (periodic fatigue/HP tick) and a buff that
raises to-hit; assert the ticks fire on the SA-12 queue at the scheduled sim times, the buff modifies the
§6 roll while active, and `RemoveEffect`/expiry cleanly ends it with no leftover modifier. Also run in TB from time 0 with §15 increments: expiry due at 250 ms fires after a 3-AP action
reaches 300 ms; an event due at 350 ms fires after end-turn reaches 400 ms; refused actions and
paused wall time fire neither. (Guards §13/§15; provisional policies.)

**T-CB-8 — the §18 TB exchange.** Build the exact §18 scenario (config numbers from §18). Assert the AP
spends, the hit for 4 after DR 2, the fumble on the scripted crit-miss roll, the exact attachment-point
sequence, and that two runs produce a byte-identical `--trace`. (Guards the integrated flow + D-025.)

**T-CB-9 — RT↔TB switch preserves state.** Start a fight in RT with partial AP + an active effect, switch
to TB mid-fight, assert remaining AP and the pending effect/TimeEvent survive the switch and the first TB
turn resumes correctly; switch back to RT. (Guards §1/§2/`CB-MODE`/`CB-SWITCH`.)

**T-CB-10 — co-op turn ownership & break.** Two controlled characters (P1 PC, P2 companion) in TB. Assert
P2 may act/end **only** the companion's turn (its inputs on the PC's/AI's turn are ignored and not queued),
either player may trigger the shared break, a mid-combat dialogue is P1-only (P2 input dropped), and the
companion stays inside P1's visibility set every tick. (Guards §14, D-012/D-024, SA-19.)

**T-CB-11 — determinism across runs/arches.** Run T-CB-8/T-CB-9 twice with the same scripted PRNG + clock;
assert a byte-identical `--trace` CSV, and (when the arm64 VM is up, B-022/B-041) that the aarch64 trace
equals the x86_64 trace. (Guards D-025/D-026; integer/float-free combat path.)

---

## 20. Observation / aggregate checks to resolve the numbers (B-079)

Run against the **original under Proton** (the parity oracle, D-022) and the user's Mac data
(`~/arcanum-native-port-data/`, where saves + `Rules\*.mes` + object data live — **not** this box), with
throwaway `/tmp` scripts kept **outside the repo**; record **only** numbers/aggregates (rates, integer
thresholds, histograms, tick counts, yes/no outcomes) — **never game text, `Rules\*.mes` lines, save bytes,
or screenshots into git** (LEGAL §6). Each check resolves a `CB-*` observation.

1. **AP pool & costs** (`CB-AP`/`CB-APCOST`) — in TB, read the AP pool for creatures of known Speed and
   the AP spent per move/attack/reload/item/stand; derive the pool-from-Speed rule and the cost table.
   Numbers only.
2. **AP↔time** (`CB-APTIME`) — in RT, measure the sim-tick interval between a creature's successive attacks
   for a few weapons (via the oracle `--trace`/present log, B-055) and derive the AP-recharge / cooldown
   rate; test Speed/weapon dependence. In TB, measure game-time deltas for accepted/refused actions,
   voluntary end-turn, exhausted turns and round wrap; place an observable timed effect across each
   boundary to establish due-event interleaving and progress during idle input/breaks. Tick/ms counts only.
3. **Initiative / sub-turn** (`CB-INIT`) — observe turn order vs Speed over several rounds; determine
   fixed-Speed vs per-round roll vs sub-turn tick, and the equal-initiative tie-break.
4. **Mode switch & auto-* ** (`CB-MODE`/`CB-SWITCH`/`CB-AUTO`) — observe RT↔TB entry/exit triggers, the
   `auto_switch` option + default, and the `auto_attack` repeat behaviour + its setting/default.
5. **To-hit** (`CB-TOHIT`) — over many scripted identical attacks with known skills/stats/weapon/range,
   histogram hit vs miss to back out the chance formula shape (percentile vs opposed vs d20) and the LOS/
   prone/stealth modifiers. Rates only.
6. **Damage & resistance** (`CB-DMG`/`CB-RESIST`) — over many hits with known weapon vs known armour/
   resistance, histogram applied damage to back out the base range, the Str/mod term, and the DR-vs-
   resistance maths (subtractive vs percentage vs both). Compare `Damage` and
   `ApplyUnresistableDamage` with armour DR, coverage/AC and per-type resistance varied independently;
   determine which stages, if any, each bypasses (with B-062).
7. **Damage types** (`CB-DMGTYPE`) — enumerate the damage-type set and per-type resistance fields from the
   object body (SA-04, shared with B-067/B-068) + `Rules\*.mes`; distinct type ids only, no values.
8. **Crit/fumble** (`CB-CRIT`/`CB-FUMBLE`) — measure the crit-hit and crit-miss trigger rate vs skill/
   weapon and dump the result-table *structure* (categories/counts, not the text) from the rules tables.
9. **Fatigue** (`CB-FATIGUE`/`CB-UNCON`) — measure the fatigue pool size, spend per action/run, regen rate,
   and the 0-fatigue consequence (unconscious vs other) + recovery.
10. **Death/dying** (`CB-DEATH`) — confirm whether ≤0 HP is immediate death or a dying state, the
    invulnerable clamp, surrender, and the resurrect-restored state; death XP via `xp_critter` (counts).
11. **Combat save** (`CB-SAVE`) — determine whether an in-combat save stores initiative/whose-turn/AP, or
    saving is blocked/round-reset in a fight; cross-check against the SA-17 round-trip (B-070). Yes/no +
    candidate container/field change counts, no bytes. Isolate HP/fatigue/AP/effect/flag mutations
    across saves, including PC/companion V2 SAR vs ordinary object diffs and TimeEvent payloads;
    establish locations with B-070 before allowing writes.
12. **Script dispatch** (`CB-HOOKS`, with B-062) — attach count-only probes to lifecycle, attack,
    damage/death and Heartbeat slots on attacker/victim/other combatants. Observe entry/exit, hit,
    miss, crit, lethal damage, RT idle and TB action/idle/turn boundaries; record ordered slot/role
    events and game-time intervals, including cancellation effects. No script text in git.

---

## 21. Spikes / open items — all under B-079 (named observations)

Every number and rule above is **UNVERIFIED** until measured against the original under Proton (D-022) +
the Mac data. Build the combat core now from the **model** (§1–§15); keep every number as a **config/data
constant** and isolate behavioural choices behind explicit policy/state-machine seams (§21 impl note).
Measured numbers can replace constants; measured rules may require control-flow changes.

| ID | Unknown | Method / resolves |
|---|---|---|
| **CB-MODE** | Do RT and TB share one AP economy, or does TB refill a pool per turn? partial-AP reconciliation across a switch | §20 checks 1/4; observe AP in both modes |
| **CB-SWITCH** | RT↔TB entry/exit triggers + the `auto_switch` option/default (§2/§10) | §20 check 4 under Proton |
| **CB-AP** | AP pool size from Speed; end-of-turn carry-over rule (§3.1) | §20 check 1 |
| **CB-APCOST** | Per-action AP cost table (move/attack/reload/item/cast/stand; diagonal move) (§3.2) | §20 check 1 |
| **CB-APTIME** | RT recharge/swing time; TB action/AP/end-turn/round game-time increments, idle progress and due-event interleaving (§5/§15) | §20 check 2 via oracle (B-055) |
| **CB-INIT** | Initiative derivation + sub-turn scheme + equal-initiative tie-break (§4) | §20 check 3 |
| **CB-SPEED** | How the Speed stat maps to AP pool / initiative / cadence (shared with SA-15) (§3/§4/§5) | §20 checks 1/2/3; cross-ref SA-15 |
| **CB-TOHIT** | To-hit roll type + formula + skill/stat/weapon/range/LOS/prone/stealth modifiers (§6) | §20 check 5; histograms |
| **CB-DMG** | Base-damage source + attacker modifiers + the damage arithmetic (§7) | §20 check 6; histograms |
| **CB-DMGTYPE** | The damage-type enumeration (count/ids; is "fatigue" a type?) (§8) | §20 check 7; object body + rules |
| **CB-RESIST** | Resistance/AC/coverage maths + stacking + unresistable bypass (§7/§8) | §20 check 6 |
| **CB-CRIT** | Critical-hit trigger bands + effect table structure (§9) | §20 check 8 |
| **CB-FUMBLE** | Critical-miss (fumble) trigger + mishap table structure (§9) | §20 check 8 |
| **CB-AUTO** | Auto-attack repeat behaviour + its toggle/default (§10; AI target choice → SA-16) | §20 check 4 |
| **CB-FATIGUE** | Fatigue pool size, spend/regen rates, fatigue-damage routing (§11) | §20 check 9 |
| **CB-UNCON** | 0-fatigue unconsciousness consequence + recovery (§11/§12) | §20 check 9 |
| **CB-DEATH** | ≤0 HP immediate death vs a dying state; invulnerable/surrender/resurrect mechanics; death XP/loot (§12) | §20 check 10 |
| **CB-HOOKS** | Lifecycle/attack/damage/death recipients, order/cancellation; combat Heartbeat cadence (§13) | §20 check 12; count-only probes, with B-062 |
| **CB-SAVE** | Combat-field locations (HP/fatigue/AP/effects/flags/events, including V2 SAR); in-combat save allowance and turn restoration (§15) | §20 check 11; cross-ref SA-17 B-070 |

**Cross-spike dependencies:** damage/resistance/AC fields share the SA-04 object-body table (B-067/B-068);
the AP↔time rate feeds/uses SA-12 B-071 (S2g) and the oracle B-055; follower/enemy combat AI + target
selection is **SA-16** (`ai.md`); spell/tech combat effects + the effect catalog are **SA-09**
(`magick-tech.md`); combat XP tables are rules data (SA-14/SA-15). SA-08 cross-references those by filename
only; it does not write their content.

> **Note for the impl team.** Combat is a **determinism-critical, float-free, no-per-tick-heap integer
> path** (D-025/D-026, perf-budget CPU row), reached from the SA-06 VM and persisted through SA-17. Build
> the resolver, the AP economy, the TB turn loop, the fatigue/death state machine and the §13 script hooks
> now from §1–§15 as a provisional port model (names establish surfaces, not dispatch semantics); keep **every
> original-specific number** (AP pool/costs, formula coefficients, resistance values, crit bands, fatigue
> rates, the AP↔tick rate) behind a **config/data constant** read at startup — the SA-11/SA-12 discipline.
> Separately define explicit **policy/state-machine seams** for RT/TB AP refill and reconciliation
> (`CB-MODE`/`CB-AP`), resistance formula/ordering (`CB-RESIST`), immediate-death versus dying transitions
> (`CB-DEATH`), and hook recipients/order/cancellation (`CB-HOOKS`). These behaviours may require
> control-flow changes after observation; numeric constants alone cannot select them. Treat an unknown damage type, combat
> state or opcode as a **bounded, logged stop**, never a guess (SA-06 §5 / SA-04 §4 fail-safe). Exact
> oracle parity of the numbers (identical tick counts, D-025) is the sign-off gate (B-003/B-055/B-079),
> not a precondition for building the layer.

---

## 22. Decision recorded
**D-069** — SA-08 fixes the port's combat model as a **behaviour contract over the one object simulation**
(no new on-disk format): **two modes** (real-time and turn-based) sharing **one integer action-point
economy** and **one to-hit→damage→effects→death resolver**; **turn-based** suspends the continuous
game-time advance (SA-12 §7) and sequences creatures one at a time in a Speed-derived initiative / sub-turn
order (`Whos_Turn_Set`/`SubTurn`), spending a per-turn AP pool; **real-time** gates each creature's action
cadence by AP recharge scheduled on the SA-12 TimeEvent queue (SA-12 reserved the **AP↔time mapping** to
SA-08); a **to-hit** roll (seeded integer PRNG, SA-06 §11) over attacker skill/stat/weapon vs a defensive
value yields {miss, hit, critical hit, critical miss}, firing the SA-06 `Hit`/`Miss`/`CritterHits`/
`TakingDamage`/`CriticalHit`/`CriticalMiss`/`Dying` attachment points; **damage** = base weapon/attack ±
modifiers, typed (§8), reduced by armour DR/coverage + per-type resistance (a possible `ApplyUnresistableDamage`
bypass, UNVERIFIED → CB-RESIST/B-079) and routed to **hit points** (≤0 ⇒ death/dying, `Dying(12)`/`Kill(58)`, invulnerable clamp) or the
separate **fatigue** pool (0 ⇒ unconsciousness, `HealFatigue`/`GetFatiguePoints`); **auto-attack** and
**auto-switch** exist as grounded behaviours (follower/enemy target choice → SA-16); **co-op** adds only
input routing + turn ownership (P2 acts/ends only its assigned companion's turn, the break is shared, the
D-024/SA-13 visibility leash and the SA-19 P1-only story lockout hold in combat), with no second resolver
(D-035); combat reads its numbers from **SA-04 object fields + `Rules\*.mes`** and persists mid-combat
state through **SA-17** containers; combat-field locations, including PC/companion V2 SAR and
per-map `TimeEvent.dat`, remain CB-SAVE/B-070-UNVERIFIED: preserve opaque payloads, prohibit guessed
writes (no combat-specific save format). §15 supplies a synthetic TB clock policy; §18 defines a
reproducible roll tape and provisional hook dispatch (CB-HOOKS/B-062). The
whole path is **integer-only / float-free / no-per-tick-heap** for cross-arch determinism (D-025/D-026) and
the VIM1S budget (D-031..D-036). **Every original-specific number and rule** — AP pool/costs, RT↔TB
triggers, initiative/sub-turn scheme, the to-hit and damage formulas, the damage-type enumeration,
resistance/AC maths, crit/fumble bands + tables, fatigue rates, the unconsciousness/death rules, the auto-*
behaviours, the AP↔tick rate, and whether in-combat state is saved — is **UNVERIFIED → spike B-079** (named
observations `CB-*`, §21), measured against the original under Proton (D-022) + the Mac data; the numeric
values are **config/data constants read at startup**, not literals, so the measured values drop in without
an algorithm change (the SA-11/SA-12 discipline). Role: spec. Facts only; no game bytes/text, no decompiler
pseudo-code (LEGAL §3). · (Numbered **D-069** per the ID reserved for this task.)
