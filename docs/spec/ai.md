# SA-16 · Follower & enemy/NPC AI (`Script` / `Combat` / `Party` behaviour contract)

Facts-only spec (LEGAL §3) for **M5** — the runtime AI that drives followers (party companions) and
enemy/NPC critters. Like SA-13 (`los-visibility.md`) this is **not an on-disk file format**: the AI is engine
behaviour implemented by the `Script`, `Combat`, `Party`, `object`, `TRAP`, `broadcast` and `TimeEvent`
modules (FINDINGS §3). Its *state* rides on already-specified data — the SA-04/SA-05 object property body
(per-critter fields), the SA-06 script attachments, the `Rules\*.mes` tables (SA-03) and the save containers
(SA-17) — and its script-facing behaviour is exposed through the SA-06 condition/action opcodes (`script-vm.md` §5). Native AI and save-restoration write paths remain `UNVERIFIED → AI-WRITES` (B-080).

So this doc specifies a **behaviour contract**: the inputs AI reads, the decisions it makes (follow,
target-select, auto-attack, flee/morale, schedule), the opcodes and triggers that observe/override those
decisions, the co-op implication (a dropped/un-assigned P2 companion returns to this AI), and a list of what
must be *measured* against the original. **Combat mechanics themselves — action points, speeds, to-hit,
initiative, turn order, RT↔TB transition — are SA-08 (`combat.md`); this doc covers only the AI *decision*
layer and refers to `combat.md` for the rules it drives.** Every original-specific number or rule below is
marked `UNVERIFIED` with a named observation (`AI-*`, §18), all under the follow-up spike **B-080**.

Impl builds the AI module from this contract + the permissive sources; it never reads decompiler output,
`gamedata/rea/`, or arcanum-ce source.

**Sources & method**
- **Observation of the user's binary** (Art. 5(3), facts): FINDINGS §3 lists the game modules **`Combat`**,
  **`Party`**, **`Script`**, **`TRAP`**, `object/obj/objlist`, `MagicTech`, `broadcast`, `text_filter`,
  `player`, `Anim`/`AnimFX`, `TimeEvent`, `wallcheck`; UI modules `combat_ui` and `Intgame` (hotkeys / clock /
  spell maintain). FINDINGS §5/§5.1 (B-063) grounds the turn-based-combat/party cluster `0x4B4–0x4B9` by the
  engine's own log strings: `Combat__combat_turn_based_*`, **`turn_based`**, **`auto_attack`**,
  **`auto_switch`**, `TB_Start`/`TB_End`/`SubTurn`, `Party__read_table_size`. These establish *that* the
  engine has a turn-based combat loop, an auto-attack and an auto-switch behaviour, and a party table — not
  their numbers.
- **The user's configuration** (facts, `docs/settings-inventory.md`): the handheld `arcanum.cfg` sets
  **`auto attack 1`**, **`combat taunts 1`**, **`follower skills 1`** (plus `always run 0`, `turn-based 0`,
  `fast turn-based 0`, `difficulty 1`); the `arcanum-claw` input profile binds follower commands —
  **"followers come closer"** (Back+RB), **"followers attack"** (L3+RB) and **"Shift — stand + attack"**
  (LB). These confirm the *existence and user-facing shape* of auto-attack, follower-skill use and the
  follower command set; the exact effect of each is `UNVERIFIED`.
- **Script surface** (facts, SA-06 `script-vm.md`): the condition/action opcodes and attachment points that
  *are* AI operations — `CritterFollow`/`CritterDisband`, `Attack`/`ActionStopAttacking`,
  `GetReaction`/`SetReaction`/`AdjustReaction`, `GetFaction`/`SetFaction`, `GetSocialClass`/`GetOrigin`,
  `SetDayStandpoint`/`SetNightStandpoint`(`…Ex`), `SetAutolevelScheme`, `ActionWaitForLeader`,
  `ActionWalkTo`/`ActionRunTo`/`ActionBecomeProne`/`ActionPerformAnimation`; the conditions `IsFollowingPc`,
  `WaitingForLeader`, `ObjHasMaxFollowers`, `ObjIsInCombat`, `ObjHasSurrendered`, `ObjHasBadAssociates`,
  `ObjMetPcBefore`, `ObjJilted`, `ObjWithinRange`, `ObjCanSeeObj`/`ObjCanHearObj`, `ObjIsMonsterOfType`,
  `ObjIsAnimal`/`ObjIsUndead`, `Prowling`, `ObjHasReputation`, `MonstergenDisabled`; and the AI-relevant
  attachment points `FirstHeartbeat`/`Heartbeat`, `EnterCombat`/`ExitCombat`/`StartCombat`/`EndCombat`,
  `WillKos`, `LeaderKilling`, `LeaderSleeping`, `TakingDamage`, `CritterHits`, `Dying`, `CaughtThief`
  (`script-vm.md` §5.1/§5.2/§7.1). These pin *that* the engine exposes follow/attack/reaction/standpoint
  primitives and fires combat/follower triggers; the opcode **effects** themselves are `UNVERIFIED`
  (SA-06 B-062).
- **Rules tables** (facts, FINDINGS §4): `Rules\*.mes` includes `AutoEquip` (NPC/follower auto-equipment),
  `xp_critter` (per-critter XP award), `WMap_Rnd` (random-encounter spawns → SA-18), `BroadCastRules`
  (the `broadcast` module), `ChatColors`, and the generated `mes\%s.mes` (floated/printed AI speech). These
  are the data an AI reads/writes; their byte contents are **not on this box** and are SA-03/SA-14/SA-18
  content, not decoded here.
- **Community documentation** (facts only, no code copied; same standing as vleon1/Arkanum, terra-arcanum):
  corroborate that Arcanum has a Charisma-gated follower limit, follower alignment/reaction effects, an NPC
  day/night "standpoint" schedule system, flee/morale behaviour, and surrender — i.e. the *shape* of the
  systems the module and opcode names already imply. Used only to corroborate structure; **no number is
  adopted from community docs as an Arcanum fact.**
- **Not observed here:** no game data and **no running oracle on this box** (`gamedata/` is git-ignored and
  holds executables + gitignored REA output only). Every *rule and number* below — follow distance, the
  Charisma→follower-cap formula, target-selection priority, the flee/morale thresholds, surrender conditions,
  schedule/standpoint timing, faction/reaction→hostility mapping, and the per-field layout of AI data in the
  object body — is a **behaviour contract to confirm under Proton on the user's Mac**, marked `UNVERIFIED`
  inline and deferred to observation spike **B-080** (§17 checks, §18 spikes). What is firm here is the
  **plumbing** (which already-specified data and opcodes the AI consumes) and the **port-side contract** (a
  deterministic, integer, float-free decision layer, §6/§14) buildable and unit-testable with synthetic
  fixtures today and tuned later to match the oracle.

> **Why a contract, not a decode.** The AI has no file. The honest deliverable is: (1) the *inputs* (firm,
> cross-referenced to the format specs and the SA-06 opcode table), (2) a *deterministic decision layer* that
> is correct-by-construction for the co-op hand-off and unit-testable without game data, and (3) a list of
> what must be *measured* against the original so the port's AI behaves like it. The original's internal
> target heuristic, morale maths and schedule clock are `UNVERIFIED`; the port isolates each behind a named
> constant / resolver (§6) so matching the oracle is a tuning change, not a rewrite (same practice as ART A6 /
> PRO P1 / LOS `R_base` / D-051 / D-060 / D-062 / D-064).

## 1. What SA-16 covers (and what it defers)
| In scope here | Cross-referenced (not written here) |
|---|---|
| Follower behaviour: follow distance, follower commands, follower skills, join/leave, the Charisma-gated cap (§2–§3) | the combat mechanics a follower runs (AP/speed/to-hit) → **`combat.md`** (SA-08) |
| Auto-attack & target selection (§4) | the attack *resolution* itself (damage, to-hit) → **`combat.md`** |
| Flee / morale / surrender (§5) | — |
| Combat AI decision layer in RT and TB (§6) | turn order, AP, initiative, RT↔TB transition, speed → **`combat.md`**; the ms clock the AI ticks on → **`timing-model.md`** (SA-12) |
| NPC schedules / standpoints / wandering (§7) | the day/hour/minute clock that drives schedules → **`timing-model.md`** |
| Reactions, factions, "will kill on sight" (§8) | reaction/reputation as they touch quests/logbook → **`quests.md`** (SA-14 §9) |
| AI-related PRO/MOB object fields (§9) | the object container/wire-type decode → **`fmt-pro.md`** (SA-04) / **`fmt-mob-sec.md`** (SA-05) |
| How scripts observe/override AI (§10) | the SCR VM & opcode table → **`script-vm.md`** (SA-06); dialogue follower hooks → **`fmt-dlg.md`** (SA-07) |
| Co-op: a dropped/un-assigned P2 companion returns to this AI (§11) | which actions P2 may drive → **`player-owned-actions.md`** (SA-19); the leash → **`coop.md`** (D-046) |
| Save/script state links (§12) | the save containers → **`fmt-save.md`** (SA-17); magick/tech AI uses → **`magick-tech.md`** (SA-09) |
| LOS/hearing the AI queries | **`los-visibility.md`** (SA-13 §8: AI targeting is a listed `can_see` caller) |

SA-16 **specifies decisions + their inputs/outputs, not a new on-disk format.** It touches no bytes the
format specs do not already own.

## 2. Where AI state lives (inputs)
AI reads and writes state that is **all already specified** — this doc only wires it:

| AI state | Lives in | Spec | Read/write path |
|---|---|---|---|
| Critter AI fields (faction, reaction base, standpoints, follower-cap input, aggression/KOS, auto-level scheme, strategy) | SA-04 object **property body**, per-type critter/PC/NPC fields (bits > 63, 16/20-byte bitmap) | `fmt-pro.md` §4 / `fmt-mob-sec.md` §6 | **field layout `UNVERIFIED`** (SA-04 P1 / B-067 — the per-type wire-type table is incomplete); AI reads them via the engine, not by name → **AI-FIELDS** |
| Script attachments (combat/heartbeat/follower triggers) | SA-04 §3 `ScriptArray` → per-SAP 12-byte `GameObjectScript` | `script-vm.md` §7.2 | the attachment point fires the critter's `.scr` entry |
| Follower / party membership | `Party` module runtime state; persisted per save | `fmt-save.md` (SA-17) | `CritterFollow`/`CritterDisband`; `IsFollowingPc`/`ObjHasMaxFollowers`/`WaitingForLeader` |
| Reaction / faction values | critter object fields (above) + engine runtime | SA-04 body | `Get/Set/AdjustReaction`, `Get/SetFaction` |
| Global/PC flags & numeric vars the AI branches on | SVT scopes | `script-vm.md` §6 | SA-06 arithmetic/flag opcodes |
| Rules tables (`AutoEquip`, `xp_critter`, `WMap_Rnd`, `BroadCastRules`) | `Rules\*.mes` (SA-03) | `fmt-mes.md` | content data, read-only |
| Config toggles (`auto attack`, `combat taunts`, `follower skills`) | `arcanum.cfg` | settings-inventory.md | startup config, per-player preference |
| Time of day (schedules, day/night standpoints) | SA-12 derived game clock | `timing-model.md` | `GetCurrentHour`/`GetDaySinceStartup`; `SetDay/NightStandpoint` |
| LOS / range / hearing to a candidate target | SA-13 runtime query | `los-visibility.md` §5/§8 | `ObjCanSeeObj`/`ObjCanHearObj`/`ObjWithinRange` |

**No new on-disk field is introduced by SA-16.** If an AI field's wire type is not yet in the SA-04 table,
the object decoder **stops on it** (SA-04 §4 fail-safe); the AI layer must treat an un-decoded AI field as
*absent/default*, never guess it — same discipline as the PRO wire-type resolver and the SCR raw operands.

## 3. Follower (party companion) behaviour

### 3.1 Follow — the default non-combat state
A follower that is not being driven (by the player, by a script, or by combat) **follows its leader**: it
paths toward the leader and holds a **follow distance**, re-pathing when the leader moves or the path is
blocked. The port models this as a bounded, deterministic follow:
- Target = the leader's tile (or a free tile adjacent to it); path via the same bounded walkable planner the
  co-op leash uses (`coop.md` — fixed node budget, no per-tick heap, 64-bit tile keys), so one blocking tile
  never strands a follower that has a route.
- The follower holds position when within the follow distance and re-paths when it exceeds it.
- The exact **follow distance** (tiles), the re-path trigger, the formation for multiple followers, and
  whether distance differs RT vs TB are **`UNVERIFIED` → AI-FOLLOWDIST**. The port uses a named constant
  `ARC_AI_FOLLOW_DIST_TILES` (provisional) isolated for tuning. Distance alone guarantees neither LOS
  nor viewport inclusion; the controlled-slot leash and its release boundary are defined in §11.

### 3.2 Join / leave / the Charisma-gated cap
- **Join:** a critter becomes a follower via `SAT 21 CritterFollow` (reached from dialogue `actions`, SA-07,
  or a script). Joining is gated by the follower **cap**: `SCT 23 ObjHasMaxFollowers` is the engine's "this
  leader is already full" test.
- **Leave:** `SAT 22 CritterDisband` removes a follower; `IsFollowingPc` tests membership. A follower may also
  leave by script/quest/death or by a "wait here" command (§3.3).
- **The cap is Charisma-gated** (community-corroborated shape, confirmed by the existence of
  `ObjHasMaxFollowers` + `GetStat`): a leader's maximum simultaneous followers is a function of its Charisma
  (and possibly alignment/reputation). The **exact formula, the per-follower "cost", and any alignment term
  are `UNVERIFIED` → AI-FOLLOWCAP.** The port exposes it as a single resolver `ai_max_followers(leader)`
  (default: a named constant table keyed on Charisma) so the measured rule drops in without touching the
  join/leave logic.
- **Reaction gate:** whether a critter *will* join at all depends on its **reaction** to the leader
  (§8); `ObjHasBadAssociates`, `ObjMetPcBefore`, `ObjJilted` are conditions content uses around
  join/leave. The reaction→join threshold is `UNVERIFIED → AI-REACT`.

### 3.3 Follower commands
The handheld binds a user-facing follower command set (settings-inventory.md): **"followers come closer"**,
**"followers attack"**, and **"stand + attack"** (the Shift modifier). The engine's own party commands
(corroborated shape): *follow / come closer*, *attack (target)*, *stand your ground*, *wait here*. The port
models these as explicit party commands for AI-driven followers; P2 ownership arbitration is §11:

| Command | Effect (shape) | Backing | Status |
|---|---|---|---|
| Follow / come closer | followers resume §3.1 follow, tighten distance | input "followers come closer" | distance/behaviour `UNVERIFIED → AI-FOLLOWCMD` |
| Attack | followers pick a hostile target (§4) and engage | input "followers attack"; `SAT 36 Attack` | target rule → AI-TARGET |
| Stand your ground / stand + attack | follower holds its tile, still auto-attacks reachable hostiles | input "stand + attack" (LB) | `UNVERIFIED → AI-FOLLOWCMD` |
| Wait here | follower stops following and holds (becomes a stationary follower state) | `coop.md`: "wait here releases the slot"; `ActionWaitForLeader`/`WaitingForLeader` | explicit P1 command only; disconnect returns to follow (§11); original wait effect `UNVERIFIED → AI-FOLLOWCMD` |

`WaitingForLeader` (`SCT 52`) + `ActionWaitForLeader` (`SAT 67`) are the engine's wait/rejoin primitive; a
waiting follower rejoins when the leader returns (the exact rejoin trigger is `UNVERIFIED → AI-FOLLOWCMD`).

### 3.4 Follower skills (`follower skills 1`)
`arcanum.cfg follower skills 1` enables followers to **use their skills autonomously** out of combat —
healing, lockpicking, disarming traps (`TRAP` module), repair, etc. — rather than idling. The engine chooses
*when* a follower applies a skill and *to what*. The **skill set a follower will auto-use, the trigger
conditions, priority, and whether this is purely a convenience toggle are `UNVERIFIED → AI-FOLLOWSKILL`.**
The port gates all autonomous follower-skill use behind this config flag (off ⇒ followers never auto-use
skills) and routes each use through the same action primitives (`ActionUseItem`, skill checks) so it is
deterministic and auditable.

## 4. Auto-attack & target selection

### 4.1 Auto-attack (`auto attack 1`, `auto_switch`)
The engine has an **auto-attack** behaviour (B-063 cluster `0x4B4–0x4B9` log strings `auto_attack`,
`auto_switch`; `arcanum.cfg auto attack 1`). Contract:
- With auto-attack **on**, a critter (PC-controlled or AI) that has a valid hostile in reach/range
  **engages it automatically** without an explicit per-attack command, repeating until the target is dead,
  out of range, or the critter is interrupted.
- **`auto_switch`** = when the current target becomes invalid (dead / fled / out of LOS) the attacker
  **switches to the next valid target** by the same selection rule (§4.2) instead of idling.
- Ranged vs melee, weapon readiness (`R3 ready weapon`) and ammo are **`combat.md` mechanics**; the AI layer
  only decides *that* it auto-attacks and *whom*.
- The precise auto-attack trigger (proximity vs aggro vs being-attacked), whether it differs for the player's
  own party vs enemies, and the `auto_switch` ordering are **`UNVERIFIED → AI-AUTOATK / AI-AUTOSWITCH`.**

### 4.2 Target selection
When a critter must pick a target (combat entry, auto-attack, `auto_switch`, "followers attack"), it chooses
among **hostile, visible, reachable** candidates. Contract inputs (all firm):
- **Hostility** = the faction/reaction/KOS resolution of §8 (is this candidate an enemy of the chooser?).
- **Visibility** = SA-13 `can_see` (AI targeting is a listed caller, `los-visibility.md` §8) and/or
  `ObjCanHearObj`; an invisible/`Prowling` target may be excluded (`ObjIsInvisible`, `Prowling`).
- **Reach/range** = `ObjWithinRange` + the weapon range (`combat.md`).
- **Candidate class** = `ObjIsMonsterOfType`/`ObjIsAnimal`/`ObjIsUndead`/`ObjIsDead` filter which objects are
  even considered (e.g. do not target a corpse).

The **priority function** among valid candidates — nearest? lowest HP? highest threat? the attacker of me?
leader's target? — is the central unknown here and is **`UNVERIFIED → AI-TARGET`.** The port implements
target selection as a deterministic scored scan (`ai_pick_target(chooser, candidates)`): integer score per
candidate, stable tie-break by object id, no floats, bounded by the candidate set. The scoring weights sit in
a named table so the measured priority drops in without changing the scan. **Determinism:** the scan order and
tie-break are fixed (D-025/D-026) so the sim trace is bit-identical across arches.

## 5. Flee / morale / surrender
Arcanum critters do not all fight to the death. Three distinct behaviours (shapes corroborated; numbers
unknown):

- **Flee / morale:** a critter whose situation is bad enough (low HP / fatigue, leader dead, allies routed,
  fear effect) **breaks off and flees** instead of attacking. The port models a per-critter morale check each
  decision tick: if a bad-state predicate holds, the critter's action becomes *flee* (path away from the
  threat via the §3.1 planner) rather than *attack*. The **inputs to morale** (HP/fatigue fraction, ally
  count, fear/charm effects, courage/willpower stat, whether animals/undead/constructs are exempt), the
  **flee threshold**, and whether a fled critter can rally are **`UNVERIFIED → AI-FLEE / AI-MORALE`.**
  `ActionBecomeProne` (`SAT 93`), `HealHp`/`HealFatigue` and the fatigue conditions are related primitives.
- **Surrender:** `SCT 25 ObjHasSurrendered` + the `SF_SurrenderSpeech` script flag (`script-vm.md` §8 bit 4)
  show critters can **surrender** (a distinct non-combat state with a death/surrender speech). What *triggers*
  surrender vs flee, and what a surrendered critter does (stops attacking, can be looted/talked to), are
  **`UNVERIFIED → AI-SURRENDER`.**
- **Taunts (`combat taunts 1`):** critters float combat barks (`FloatLine`, `mes\%s.mes`). Pure presentation
  (SA-03 text); carries no AI state. The port gates barks behind the config flag.

The morale/flee/surrender decision is part of the §6 decision layer: on each AI action the order is
**surrender? → flee? → attack/target (§4) → move/follow (§3)** (the exact precedence is `UNVERIFIED`, folded
into AI-MORALE).

## 6. Combat AI in RT and TB (decision layer — rules in `combat.md`)
The AI runs the **same decision logic** in real-time and turn-based; the two modes differ only in *when* a
critter gets to act, which is a **`combat.md`/`timing-model.md`** concern:

- **Turn-based (`turn_based`, `TB_Start`/`TB_End`/`SubTurn`):** on the critter's own turn the AI runs one
  decision pass — pick action (surrender/flee/target/move per §4–§5), then spend action points executing it
  until the turn ends. Action points, initiative/turn order, `SubTurn` and end-of-turn are **`combat.md`**.
  The AI only chooses *what* to do with the turn it is given.
- **Real-time:** the AI runs a decision pass on a fixed cadence (the SA-12 logic tick; **not** display
  refresh, D-007) and issues continuous move/attack actions at original speeds (timing parity D-007).
- **Decision cadence / re-plan frequency** (how often an AI re-evaluates its target in RT, and whether it
  re-decides mid-turn in TB) is **`UNVERIFIED → AI-COMBATAI`.** The port uses a named cadence constant on the
  SA-12 clock, isolated for tuning.
- **Combat entry/exit** fire the `EnterCombat`/`StartCombat`/`EndCombat`/`ExitCombat` attachment points (§10);
  a critter's `.scr` may override the default AI at these points.
- **"Strategy"/auto-level:** `SAT 139 SetAutolevelScheme` + the critter origin/social-class reads
  (`GetOrigin`/`GetSocialClass`) imply an NPC **combat strategy / auto-level scheme** (how an NPC levels and
  which tactics it favours). The scheme set, the data that selects it, and its effect on target/action choice
  are **`UNVERIFIED → AI-AUTOLEVEL`.**

The AP↔time mapping, RT↔TB transition and speed are **explicitly deferred to `combat.md` (SA-08) and
`timing-model.md` (SA-12 §; B-071)** — SA-16 does not restate them.

## 7. NPC schedules, standpoints & wandering
NPCs that are not in combat and not followers run a **day/night schedule** ("standpoint" system):
- `SAT 45 SetDayStandpoint` / `SAT 46 SetNightStandpoint` (+ the `…Ex` variants `140`/`141`) set a critter's
  **standpoint** — the location/behaviour it adopts by time of day. The day/hour the clock reports
  (`GetCurrentHour`/`GetDaySinceStartup`, SA-12) selects which standpoint is active.
- **Wandering:** between standpoints (or with no standpoint) a critter may **wander** within an area — idle
  pathing around its home tile. The port models wandering as bounded idle pathing (same planner, small
  radius) so it never leaves its sector or spikes CPU.
- The **standpoint data layout** (how a critter's day/night standpoints are stored — object field vs script
  vs Rules table), the **switch times** (dawn/dusk hours), the **wander radius/cadence**, and whether
  schedules pause off-screen/off-map are **`UNVERIFIED → AI-STANDPOINT / AI-WANDER`.** Standpoint scheduling
  is driven through the SA-12 TimeEvent queue (a standpoint switch is a timed event), not a per-tick scan, so
  off-screen NPCs cost nothing per tick (VIM1S, §14).
- **Monster generators:** `SCT 46 MonstergenDisabled` + `SAT 110 ToggleMonsterGenerator` show areas spawn
  critters from generators (distinct from SA-18 world-map random encounters). Generator cadence/caps are
  content/`Rules` data → **`UNVERIFIED → AI-WANDER`** (spawn rules shared with SA-18 `WMap_Rnd`).

## 8. Reactions, factions & "will kill on sight" (who is hostile)
Target selection (§4) and join (§3.2) both rest on a **hostility resolution**. The firm inputs:
- **Reaction:** a per-critter, per-observer **reaction value** (`GetReaction`/`SetReaction`/`AdjustReaction`).
  High reaction ⇒ friendly/willing-to-join; low ⇒ hostile. Reaction is modified by alignment, reputation
  (`ObjHasReputation`/`AddReputation`/`RemoveReputation`), social class/origin, past events
  (`ObjMetPcBefore`/`ObjJilted`/`ObjHasBadAssociates`), Charisma and skills (Persuasion).
- **Faction:** a critter's **faction** (`GetFaction`/`SetFaction`) groups allies/enemies; same-faction
  critters do not fight, hostile factions do.
- **KOS ("kill on sight"):** the `WillKos` attachment point (`SAP 22`) is the engine's "will this critter
  attack this target on sight?" hook — the per-critter script can decide hostility. A critter's default KOS
  disposition plus the `WillKos` script override are candidate inputs to targeting. The result channel
  and the effect of suppressing its default handler are `UNVERIFIED → AI-KOS` (B-080, jointly B-062);
  `ReturnAndSkipDefault` alone does not establish hostility.

Contract: the port resolves hostility through a single `ai_is_hostile(observer, target)` that combines
faction, reaction (vs a threshold) and the `WillKos` hook, defaulting to *not hostile* when a term is
un-decoded (never guess a stranger into an enemy). The **reaction scale, the hostility threshold, the
faction model (ids, allegiance table), the alignment/reputation→reaction maths, and the default KOS rule are
`UNVERIFIED → AI-REACT / AI-FACTION / AI-KOS`.** Reaction/reputation as they feed quests and the logbook are
`quests.md` §9 (SA-14); SA-16 only consumes them for targeting/joining.

## 9. AI-related PRO/MOB object fields
AI reads per-critter data from the SA-04 object property body (per-type critter/PC/NPC fields, 16/20-byte
bitmap, bits > 63; `fmt-pro.md` §4, `fmt-mob-sec.md` §6). The AI **fields of interest** (presence inferred
from the opcodes that read them; **exact bit positions `UNVERIFIED` — SA-04 P1 / B-067, named AI-FIELDS**):

| AI field (role) | Read/written via | Notes |
|---|---|---|
| Faction / allegiance | `Get/SetFaction` (§8) | id into a faction/allegiance model (UNVERIFIED) |
| Reaction base / disposition | `Get/Set/AdjustReaction` (§8) | per-observer runtime value layered on a base |
| Standpoints (day/night) | `Set*Standpoint(Ex)` (§7) | location/behaviour by time of day |
| Follower-cap input (Charisma) | `GetStat` + `ObjHasMaxFollowers` (§3.2) | leader stat → `ai_max_followers` |
| Auto-level scheme / strategy | `SetAutolevelScheme`, `GetOrigin`/`GetSocialClass` (§6) | NPC level-up + tactics bias |
| Aggression / KOS disposition | `WillKos` hook (§8) | default hostility |
| Script attachments (combat/heartbeat triggers) | SA-04 §3 `ScriptArray` / SA-06 §7.2 | per-SAP `.scr` number |
| Follower/party membership + state | `Party` runtime + save | not a prototype field; instance/save state |

**Prototype vs instance:** a `.pro` carries the *default* AI fields for a critter template; a `.mob`/saved
object carries the *instance* overrides and runtime membership (SA-05 §0 one-object-codec, instance variant).
The AI reads whichever the VFS/save resolves. Because the SA-04 per-type wire-type table is incomplete
(every real `.pro` body currently stops at an unknown bit, `fmt-pro.md` §11.1 B-067), the **concrete AI-field
bit positions are not yet pinned** — the AI layer must use the engine's typed accessors, treat an
un-decoded field as default, and never read a raw bit it cannot type (SA-04 §4 fail-safe). Pinning the
AI-field bits is part of B-080 (shared with SA-04 P1 / B-067).

## 10. How scripts observe & override AI
A critter's `.scr` (SA-06) can both *read* AI state (conditions) and *override* AI decisions (actions) at the
AI-relevant attachment points. The engine fires the point; the critter's script entry for that point runs
(`script-vm.md` §7); its action's return code (`ReturnAndSkipDefault`/`ReturnAndRunDefault`) decides whether
the **default AI** for that point also runs:

| Attachment point | AI meaning | Typical script use |
|---|---|---|
| `FirstHeartbeat`(10) / `Heartbeat`(19) | attachment names/IDs established; cadence `UNVERIFIED → AI-HEARTBEAT` | idle/patrol/schedule use and default follow/wander/target dispatch `UNVERIFIED → AI-HEARTBEAT` (B-080, shared B-062) |
| `StartCombat`(15) / `EnterCombat`(13) | combat begins for this critter | pick a strategy, buff, flee setup |
| `EndCombat`(16) / `ExitCombat`(14) | combat ends | regroup, heal, resume schedule |
| `WillKos`(22) | decide hostility on sight (§8) | override default KOS |
| `TakingDamage`(23) / `CritterHits`(26) | reacted to being hit / landing a hit | morale, retaliate, call allies (`broadcast`) |
| `LeaderKilling`(20) | the follower's leader is attacking something | follower reaction (join the attack / object) |
| `LeaderSleeping`(29) | leader is resting | follower idle/guard behaviour |
| `Dying`(12) | this critter is dying | death speech (`SF_DeathSpeech`), drop/convert |
| `CaughtThief`(33) | caught the PC stealing | reaction/hostility |

Action-side AI overrides: `Attack`(36)/`ActionStopAttacking`(109) force/stop attacking a target;
`CritterFollow`(21)/`CritterDisband`(22)/`ActionWaitForLeader`(67) drive party membership;
`ActionWalkTo`(69)/`ActionRunTo`(74)/`ActionBecomeProne`(93)/`ActionPerformAnimation`(62)/`SetRotation`(133)
move/pose the critter; `SetDay/NightStandpoint`(45/46) and `SetAutolevelScheme`(139) set schedule/strategy.
The port runs these through the SA-06 VM; an **unknown opcode or un-modelled operand stops and surfaces a
note** (SA-06 §5 / B-062), it does not fall through to a guessed AI action. The **opcode effects themselves
are `UNVERIFIED` (SA-06 B-062)** — SA-16 relies on *which* opcode fires, not on a decoded effect.

## 11. Co-op implications (D-046 / D-012 / coop.md)
SA-16 is the AI a **co-op P2 companion returns to**. The co-op leash (`coop.md`, D-040/D-046) and SA-19
(`player-owned-actions.md`) decide *when* P2 drives a companion; **when P2 does not, SA-16 drives it:**

- **Un-assigned companion:** uncontrolled companions "keep original follower AI" (coop.md §slot assignment) —
  i.e. §3 follow + §4 auto-attack + §5 flee/morale + §8 hostility, exactly as single-player.
- **P2 drops / disconnects:** `arc_coop_leave` returns the companion to **AI/follow** (D-046 — slot released,
  P2 → SPECTATE) so a mid-session drop never soft-locks P1. The hand-back is to the §3.1 follow state.
- **"Wait here":** releases the slot from P2 (D-024) → the follower becomes the §3.3 *wait* state
  (`WaitingForLeader`), not spectating-controlled; it rejoins when the leader returns.
- **Leash boundary and enforcement (port policy):** while the slot is P2-controlled, the co-op clamp
  checks LOS ∩ range ∩ viewport against proposed P1 movement/scroll each tick, holding P1 and applying
  bounded companion catch-up as specified in `coop.md` (including TB turn ownership and global break).
  Process slot release atomically before that tick's input/AI dispatch: discard queued P2 actions, retain
  the companion's actual tile/state, switch P2 to SPECTATE and select follow (disconnect) or wait (explicit
  P1 command). Release itself never moves the companion. Visibility holds up to release; afterwards
  ordinary AI follow/wait has no P1 clamp and may leave LOS or the viewport. No continuing visibility
  guarantee is imposed on an uncontrolled follower, consistent with SA-13 T-LOS-9.
- **Control arbitration:** while P2 owns the slot, autonomous follow, target selection, attack, flee and
  skill decisions are suspended; they cannot replace P2 movement/attacks, spend AP or end P2's turn.
  Only the explicit co-op leash catch-up above may move the controlled companion, under its existing
  turn/break rules. On release, SA-16 resumes from actual state with no queued autonomous action replay.
  SA-19 keeps story choices P1-only. Automatic scripted state changes remain simulation events under
  SA-19/D-058; they do not grant the autonomous decision layer control of P2's character.
- **Determinism:** the hand-off is deterministic (the AI resumes from the companion's actual tile/state,
  D-046's "reconnect resumes where the companion was"); no RNG, no float, so the co-op trace stays
  byte-identical (D-025/D-026).

## 12. Save & script state links
- **Save (SA-17):** follower/party membership, the co-op slot (D-060 `coop.sav` sidecar), each critter's
  instance AI fields (faction/reaction overrides, standpoints, auto-level scheme), and its script-attachment
  counters (SA-06 §6 durable local state) persist as **object/instance state** in the save `.tfaf` tree
  (`fmt-save.md`). SA-16 adds **no new save payload**; the AI reads/writes already-specified object state,
  `data.sav`/`data2.sav` globals (flags/vars it branches on) and the per-map `mobile.md`/`.mdy` object diffs.
  Standpoint timers ride the SA-12 `TimeEvent.dat` queue (a scheduled standpoint switch). Preserve unknown AI
  fields **verbatim** on round-trip (SA-17 discipline).
- **Script (SA-06):** the opcode table documents script-facing operations, not an exclusive durable
  write path. Whether native AI and save restoration mutate the same state independently is
  **`UNVERIFIED → AI-WRITES` (B-080, shared B-062/B-070)**. Port design: script calls and native AI use
  shared typed state accessors; save restoration restores that state without fabricating opcode calls.
  Unknown opcode effects remain `UNVERIFIED` (B-062); an opcode name alone does not establish an effect.

## 13. UAP / HighRes differences
- UAP 2.0.2 adds **content** (Race-Mod critters, beta NPCs, more scripts/dialogue) and patches critter
  prototype fields (`ProtoFieldPatch`, SA-04 §6) — faction/reaction/standpoint/strategy values, follower
  rosters. The **AI engine behaviour is unchanged**; UAP critters use the same follow/target/flee/schedule
  systems. Read UAP critters **as installed** (D-008/D-021).
- The B-063 `.text` diff found UAP ships a few **turn-based-combat/party code fixes** in cluster
  `0x4B4–0x4B9` (`Combat__combat_turn_based_*`, `turn_based`, `auto_attack`, `auto_switch`, `Party__…`;
  FINDINGS §5). These are **combat/party bugfixes**, not new AI systems; the exact fix per run is
  `UNVERIFIED` (B-066, residual). SA-16 targets the fixed (UAP-installed) behaviour, which is the parity
  oracle (D-022).
- UAP behaviour toggles **No XP Per Hit** and **Master Educator** are forced **off** on the handheld
  (D-008/D-021/D-028) — normal XP/training. Any UAP-added AI opcode would appear as an SA-06 unknown opcode
  (§10, SA-06 §10 stop rule) and is enumerated in B-080/B-062, not assumed.
- arcanum-ce is **not** a reference (D-003); no AI behaviour is admitted from it.

## 14. VIM1S lean impl notes (per perf-budget.md, D-025/D-026/D-034/D-036)
- **Budgeted per-tick work.** The AI decision layer is on the logic path (D-036: not `--stats`). Each decision
  pass is **pure integer/byte** — no FPU, no per-tick heap. Target selection is a bounded scored scan over a
  small candidate set; follow/flee/wander pathing uses the **same bounded fixed-budget planner as the co-op
  leash** (`coop.md`: fixed node budget, 64-bit tile keys, no per-tick heap) so one AI critter cannot blow the
  16.6 ms tick (perf-budget CPU row).
- **Off-screen NPCs cost ~nothing per tick.** Schedules/standpoints are driven by the SA-12 **TimeEvent
  queue** (a standpoint switch is a timed event), not a per-tick scan of every NPC on the map; only active
  (near/in-combat) critters run a per-tick decision. Wandering is a small bounded idle path, not a replan
  every tick.
- **Determinism (D-025/D-026).** Any randomness in AI (flee rally, wander direction, tie-breaks) must use the
  engine's **integer seeded PRNG** (SA-06 §11 `Random`) and the fixed-ms clock (SA-12/B-008) — never
  `rand()`/wall time — and target selection/tie-breaks use a fixed order + stable object-id tie-break, so the
  sim trace is bit-identical across x86_64/aarch64. The AI is float-free.
- **No preload.** Critter prototypes/scripts load lazily through the VFS + the decoded-asset LRU (D-034/D-047);
  AI holds no global critter table resident. Parsed `.scr` scripts for active critters stay in the same byte
  budget (SA-06 §11).
- **Co-op (D-035).** The AI adds no render target and no second sim; a P2 hand-off (§11) is a state transition
  on the existing companion object, so co-op's ≤5% CPU / ≤16 MB budget is unaffected.
- **Tuning seams.** Every `UNVERIFIED` number (§18) sits behind a named constant / resolver
  (`ARC_AI_FOLLOW_DIST_TILES`, `ai_max_followers`, `ai_pick_target` weights, morale thresholds, decision
  cadence, standpoint switch hours) so B-080's measured values drop in as config constants with **no algorithm
  change** (same practice as LOS `R_base`/`R_eff`).

## 15. Worked example — one synthetic AI scenario decoded by hand
All values **invented**, derived only from §3–§10 (no game data). A caravan-guard NPC `G`: by day it stands
at a post; it is hostile to the player only if the player's reputation is bad; in combat it auto-attacks the
nearest hostile, and flees below a morale threshold. The fixture references the `WillKos` and `Heartbeat`
attachment names (SA-06); it supplies mock host results rather than inventing SCR operands.

The following is an **explicit synthetic mock-host policy**, not SCR syntax or an observed attachment
return convention: bad associates yields a host hostility result of true; otherwise the host uses the
fixture's faction/reaction result. A separate scheduler drives the standpoint and combat decision passes.
`ReturnAndSkipDefault` only suppresses the default handler; it has no documented `hostile` operand and
must not be interpreted as setting hostility. The actual `WillKos` result channel/effect is
**`UNVERIFIED → AI-KOS` (B-080, jointly B-062)**. Heartbeat cadence and default AI dispatch are
**`UNVERIFIED → AI-HEARTBEAT`**; the fixture does not require a heartbeat to drive AI.

Runtime trace (synthetic policy, §6 decision order, all constants provisional/UNVERIFIED):
1. **Day, no combat.** The fixture scheduler activates the day standpoint; `G` paths to its post tile
   (port TimeEvent policy, §7), then idles (wander radius 0). No per-tick path once parked.
2. **Player (bad reputation) enters sight.** The mock visibility query returns true; the mock host's
   bad-associates policy returns hostile. `G` enters combat; the fixture dispatches `StartCombat`.
3. **Combat decision pass (§6).** Order: surrender? no → flee? HP 100% ≥ threshold → no → target: nearest
   visible hostile = player (`ai_pick_target`, §4, nearest-wins *provisional*) → auto-attack (§4.1).
4. **`G` drops to low HP.** Next decision pass: flee? HP < `morale_flee` (provisional) → action becomes
   *flee*: path away from the player via the bounded planner (§5). `auto_switch` does not re-engage while
   fleeing.
5. **Player leaves / `G` escapes.** `EndCombat` fires → `G` resumes the day standpoint (§7).

**What is fact vs synthetic here:** SA-06 establishes the named opcodes and attachment IDs. Their
trigger timing, default handlers and hostility result channel are not established by those names.
The trace's transitions, mock query results and host hostility policy are synthetic, as is the port
surrender→flee→target→move decision order. Original target priority (AI-TARGET), morale/flee maths
(AI-MORALE/FLEE), schedule/wander rules (AI-STANDPOINT/WANDER), KOS/reaction resolution (AI-KOS/REACT)
and heartbeat dispatch (AI-HEARTBEAT) remain `UNVERIFIED` under B-080.

## 16. Implementer acceptance tests (synthetic fixtures — no game data)
Author these with a mock world (fake map grid + fake critter objects + a mock SA-06 host, as in
`tests/test_vm.c` / `tests/test_coop.c`); all values invented, derived only from §3–§11. They lock the
**port contract** (determinism, bounds, the decision order, the co-op hand-off), not the original's numbers.

- **T-AI-1 — follow holds distance & re-paths.** Leader moves away; a follower outside
  `ARC_AI_FOLLOW_DIST_TILES` re-paths toward it via the bounded planner and stops once inside; a wall between
  them is routed around within the node budget; an unreachable leader yields a stable "no path" result (no
  crash, no heap growth). (§3.1)
- **T-AI-2 — follower cap gates join.** With `ai_max_followers(leader)` = N (stub), the (N+1)-th
  `CritterFollow` is refused and `ObjHasMaxFollowers(leader)` reads true at N; `CritterDisband` drops the count
  and allows one more. (§3.2)
- **T-AI-3 — follower commands.** "Wait here" puts a follower in the `WaitingForLeader` state (stops
  following, holds tile); "come closer" resumes follow; "stand + attack" holds tile but still auto-attacks a
  reachable hostile. (§3.3)
- **T-AI-4 — target selection is deterministic.** Given a fixed candidate set, `ai_pick_target` returns the
  same target across runs and across x86_64/aarch64 (stable scan order + object-id tie-break); a dead/invisible
  candidate is excluded; with `auto_switch` on, invalidating the current target selects the next by the same
  rule. (§4)
- **T-AI-5 — hostility resolver defaults safe.** `ai_is_hostile` with an un-decoded faction/reaction term
  returns *not hostile* (never guesses an enemy); an explicitly synthetic mock-host hostility result overrides to hostile (not a `ReturnAndSkipDefault` effect);
  same-faction candidates are never targeted. (§8)
- **T-AI-6 — decision order.** With scripted critter state, assert the pass evaluates
  surrender → flee → target → move in order: a surrendered critter does not attack; a below-threshold-morale
  critter flees instead of attacking; otherwise it targets then (if no target) follows. (§5/§6)
- **T-AI-7 — unknown opcode / un-decoded field is a clean stop, not a guessed action.** An AI attachment entry
  with an unknown SAT opcode halts that entry with a note (SA-06 §5) and the critter falls back to *default
  AI*, not to a fabricated action; an un-decoded AI object field reads as default/absent (§9), never a raw
  bit. (§9/§10)
- **T-AI-8 — co-op ownership and hand-off boundary.** While assigned, propose P1 moves around a wall
  corner and across viewport edges: the clamp holds P1 whenever the companion would leave visibility;
  catch-up respects P2's TB turn and global break. Autonomous AI cannot override P2 movement/attack,
  spend AP or end the turn. Disconnect at each boundary atomically releases the slot, discards queued
  P2 actions and resumes follow at the unchanged tile; explicit P1 "wait here" instead selects wait.
  After release P1 may round the corner or scroll away; no visibility assertion or P1 clamp remains.
  Assert bounded follow re-pathing or stable no-path, and byte-identical traces across runs. (§11)
- **T-AI-9 — schedule via TimeEvent, not per-tick scan.** A standpoint switch scheduled at hour H fires once
  when the SA-12 clock crosses H (one TimeEvent), not every tick; an off-screen NPC with a parked standpoint
  consumes no per-tick path work. (§7/§14)
- **T-AI-10 — determinism & float-free.** The whole AI decision path produces a bit-identical integer trace on
  two runs and contains no float in sim state (grep the sim struct / assert the trace hash), matching D-025/
  D-026. (§14)

## 17. Observation & aggregate checks to run under Proton / on the user's Mac (B-080)
Run against the **original under Proton** (the oracle, D-022) and the user's Mac data
(`~/arcanum-native-port-data/`) with throwaway `/tmp` scripts kept **outside the repo**; record **aggregate
stats / numbers / yes-no outcomes only** (counts, histograms, integer radii/thresholds, distinct faction/
scheme ids, observed decision outcomes) — **never game bytes, critter/dialogue text, map/tile values, save
bytes or screenshots into git** (LEGAL §3/§6). Each check validates a claim above.
1. **Follow distance** — observe a follower trailing a moving leader; measure the held distance (tiles) and
   the re-path trigger, RT vs TB (AI-FOLLOWDIST). 
2. **Follower cap** — vary a PC's Charisma and count the max simultaneous followers accepted; derive the
   cap-vs-Charisma relation and any alignment/reputation term (AI-FOLLOWCAP). Aggregate counts only.
3. **Join/leave gate** — observe at what reaction a critter will/won't join; record the reaction threshold and
   the role of `ObjMetPcBefore`/`ObjJilted`/`ObjHasBadAssociates` (AI-REACT).
4. **Follower commands & skills** — map each handheld follower command to its in-game effect; observe whether
   `follower skills 1` triggers autonomous skill use and which skills/triggers (AI-FOLLOWCMD/AI-FOLLOWSKILL).
5. **Auto-attack / auto_switch** — observe the auto-attack trigger (proximity/aggro/retaliate) and the target
   `auto_switch` order when a target dies (AI-AUTOATK/AI-AUTOSWITCH).
6. **Target priority** — set up multiple valid hostiles and observe which an AI picks across repeats; infer the
   scoring (nearest / lowest-HP / threat / attacker-of-me) and the tie-break (AI-TARGET).
7. **Morale / flee / surrender** — observe the HP/fatigue/ally-state at which critters flee vs surrender, which
   critter classes are exempt, and what a surrendered critter does (AI-FLEE/AI-MORALE/AI-SURRENDER).
8. **Schedules** — observe standpoint switch times (dawn/dusk hours), wander radius/cadence, and whether
   schedules run off-screen/off-map; confirm they ride the TimeEvent queue (AI-STANDPOINT/AI-WANDER).
9. **Hostility model** — observe faction/reaction→hostile outcomes and the default KOS disposition; enumerate
   distinct faction ids seen (counts only) (AI-FACTION/AI-KOS).
10. **AI object fields** — over the Mac `.pro`/`.mob` corpus, once the SA-04 per-type wire-type table is
    advanced (B-067/P1), report which `(objectType,bit)` fields carry faction/reaction/standpoint/strategy
    (presence histograms only, no values) (AI-FIELDS, shared with SA-04 P1).
11. **Auto-level / strategy** — enumerate the distinct auto-level/strategy scheme ids (`SetAutolevelScheme`)
    and the origin/social-class reads, and observe their effect on tactics (AI-AUTOLEVEL).
12. **Decision cadence** — observe how often an RT AI re-evaluates its target and whether a TB AI re-decides
    mid-turn (AI-COMBATAI). Timing shared with SA-12/B-071, combat rules with SA-08.

13. **Heartbeat dispatch** — measure FirstHeartbeat/Heartbeat timing, off-screen and combat behaviour,
    and whether/how default handlers drive follow/wander/target (AI-HEARTBEAT, jointly B-062).
14. **Durable writes** — compare script-triggered, native-AI and save-restoration changes to membership,
    reaction and standpoints; identify independent write paths (AI-WRITES, jointly B-062/B-070).

## 18. Spikes (unknowns + how to resolve) — all under B-080
| ID | Unknown | Method |
|---|---|---|
| **AI-FOLLOWDIST** | Follow distance, re-path trigger, multi-follower formation, RT vs TB | §17 check 1 under Proton |
| **AI-FOLLOWCAP** | Charisma→max-followers formula, per-follower cost, alignment term | §17 check 2 (vary Charisma, count) |
| **AI-FOLLOWCMD** | Exact effect of each follower command (come closer / attack / stand / wait / rejoin) | §17 check 4 |
| **AI-FOLLOWSKILL** | Which skills a follower auto-uses, triggers/priority (gated by `follower skills`) | §17 check 4 |
| **AI-TARGET** | Target-selection priority function + tie-break | §17 check 6 (repeat-observe) |
| **AI-AUTOATK** | Auto-attack trigger (proximity/aggro/retaliate), party vs enemy difference | §17 check 5 |
| **AI-AUTOSWITCH** | `auto_switch` re-target ordering when a target becomes invalid | §17 check 5 |
| **AI-FLEE / AI-MORALE** | Flee inputs (HP/fatigue/allies/fear/willpower), threshold, rally, class exemptions, decision precedence | §17 check 7 |
| **AI-SURRENDER** | What triggers surrender vs flee; surrendered-state behaviour (vs `SF_SurrenderSpeech`) | §17 check 7 |
| **AI-STANDPOINT / AI-WANDER** | Standpoint data layout, day/night switch hours, wander radius/cadence, generator rules, off-screen behaviour | §17 check 8 (shared SA-18 `WMap_Rnd`) |
| **AI-REACT / AI-FACTION / AI-KOS** | Reaction scale + hostility threshold, faction/allegiance model, default KOS, WillKos result channel/skip-default effect, alignment/reputation→reaction maths | §17 checks 3/9 (shared SA-14 §9 and B-062) |
| **AI-AUTOLEVEL** | NPC auto-level/strategy scheme set + what selects it + tactical effect | §17 check 11 |
| **AI-COMBATAI** | RT re-plan cadence, TB mid-turn re-decide; the RT↔TB/AP mechanics themselves | §17 check 12 (rules → **`combat.md`** SA-08; clock → SA-12/B-071) |
| **AI-HEARTBEAT** | FirstHeartbeat/Heartbeat cadence, trigger conditions and default AI dispatch | §17 check 13 (shared B-062) |
| **AI-WRITES** | Native AI/save-restoration durable writes independent of script opcodes | §17 check 14 (shared B-062/B-070) |
| **AI-FIELDS** | Exact `(objectType,bit)` positions of the AI fields in the SA-04 body | §17 check 10 (shared **SA-04 P1 / B-067**) |

> **Note for the impl team.** Build the AI **decision layer** now from §3–§11 (the contract is firm: the
> inputs, the opcode/trigger surface, the decision order, the co-op hand-off, and the determinism/bounds
> rules) exactly like the LOS module (SA-13): a deterministic, integer, float-free decision pass with every
> `UNVERIFIED` number isolated behind a named constant/resolver (§14). Use the engine's typed accessors for AI
> object fields (do **not** read raw bits that SA-04's table cannot type yet, §9), use shared typed state accessors (§12), route script calls through SA-06 and **stop on an unknown opcode** rather than guess (§10), and keep the whole path
> off the FPU and off the per-tick heap. B-080 measures the numbers and folds them into the constants/resolvers
> with no algorithm change.
</content>
</invoke>
