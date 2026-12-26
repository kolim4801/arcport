# SA-06 · SCR: compiled event-script VM (`.scr`)

Facts-only spec (LEGAL §3) for **spike S1 / B-033**. Impl team builds the VM from this doc + the permissive
sources below; it never reads decompiler output, `gamedata/rea/`, or arcanum-ce source.

**Sources & method**
- **ArcNET** (MIT, `Bia10/ArcNET`, commit `baa7cb5`, `LICENSE` = MIT, re-verified via GitHub API 2026-10-30):
  files read via the GitHub API 2026-10-30 —
  `src/Formats/ArcNET.Formats/ScriptFormat.cs` (the `.scr` reader/writer),
  `ScriptConditionType.cs` (SCT_*), `ScriptActionType.cs` (SAT_*), `ScriptValueType.cs` (SVT_*),
  `ScriptFocusObject.cs` (SFO_*), `ScriptAttachmentPoint.cs` (SAP_*), `ScriptFlags.cs` (SF_*),
  `src/GameObjects/ArcNET.GameObjects/GameObjectScript.cs` (the 12-byte object→script attachment),
  `src/Formats/ArcNET.Formats/DialogFormat.cs` (the `.dlg` text reader),
  the `ScriptDumper.cs` diagnostic and `ScriptFormatTests.cs` (offset/size assertions).
  **Impl may copy this MIT code** per D-004.
- **Observation of the user's binary** (Art. 5(3), facts): FINDINGS §3 lists a **`Script`** game module and a
  `TRAP` module; FINDINGS §4 counts the extension refs `.scr` and `.dlg` in `Arcanum.exe`. No `.scr` opcode
  strings were dumped here beyond those module names.
- **Community documentation** (facts only, no code copied; same standing as vleon1/Arkanum in spec-areas
  "facts only"): terra-arcanum modding docs describe 36 script attachment points (an *Eventscripts.rtf* by
  Tim Cain) and an event-script = name + flags + line count + lines. Used only to corroborate structure.
- **Not observed here:** **no `.scr` / `.dlg` bytes are on this box** (`gamedata/` is git-ignored and holds
  executables + gitignored REA output only — no game-asset bytes). Every opcode *semantic* and every
  byte-level claim below is sourced from ArcNET + exe strings, **not** from Ziji's scripts, and is therefore
  **to verify on user data (Mac)** — the DATs live on the user's Mac (`~/arcanum-native-port-data/`), not
  here. That validation is **deferred → B-062** and runs the §14 aggregate checks on the Mac (aggregate
  stats only; no script bytes or text into git).
- All integers **little-endian**. Offsets are 0-based within the **decompressed** `.scr` stream (the VFS/zlib
  layer of SA-01 has already produced the plain bytes). `.scr` entries are a fixed-size binary record array —
  no compression inside the file beyond the archive's.

## 1. What a `.scr` is
A `.scr` is a **compiled event script**: a tiny bytecode-free record table interpreted by the engine's
`Script` module. Each file is addressed at runtime by a **script number** (not by filename; the naming of the
on-disk file is an SA-20/editor concern and `B-062`). A game object (critter, portal, container, scenery,
trap, item, or a map/sector) **attaches** a script to one or more **attachment points** (SAP_* — "on examine",
"on use", "on dialog", "each heartbeat", …, §7). When the engine fires an attachment point on an object, it
runs that object's script for that point.

A script is **not** a free instruction stream. It is an array of fixed-size **condition/action entries**: for
each entry the engine evaluates one **condition** opcode and, depending on the boolean result, runs one
**then** action or one **else** action (§3). ArcNET's reader interprets the entry array as **indexed by
attachment point** — entry `i` is the script's behaviour for attachment point `i` (§7). The condition and
action opcodes, their operands, and the variable scopes they read/write are the "VM" this doc specifies.

This is distinct from the **DLG** expression language (§9): `.dlg` files carry *text* condition/action
expressions in a separate inline DSL, reached *from* a `.scr` via the `Dialog` action. The DLG DSL grammar is
SA-07 territory; §9 covers only how the two link.

```
[ ScriptHeader : 8  ]      runtime scratch (flags+counters), 0 on disk
[ metadata     : 56 ]      description[40] + flags(4) + num_entries(4) + max_entries(4) + ptr(4)
[ ScriptCondition : 132 ]  × num_entries   ← one condition/then/else tree per entry (= per attachment point)
```
Fixed prefix = **64 bytes** (`0x40`); entries begin at `0x40`.

## 2. File layout

### 2.1 Fixed prefix (64 bytes, offsets 0x00–0x3F)
| Offset | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0x00 | 4 | u32 | `hdr_flags` | `ScriptHeader` word 0 — **runtime state**, written `0` on disk (ArcNET `ScriptDumper`: "not meaningful off-disk") |
| 0x04 | 4 | u32 | `hdr_counters` | `ScriptHeader` word 1 — runtime counter bitmask, `0` on disk |
| 0x08 | 40 | char[40] | `description` | ASCII, **NUL-terminated C string**, zero-padded to 40; if no NUL, all 40 bytes are the name (ArcNET `ScriptFormatTests`) |
| 0x30 | 4 | u32 | `flags` | `SF_*` behaviour bitmask (§8). Stored as 4 bytes; all defined bits fit the low 16 |
| 0x34 | 4 | i32 | `num_entries` | count of `ScriptCondition` records that follow |
| 0x38 | 4 | i32 | `max_entries` | allocation hint; ArcNET **discards** on read, writes `== num_entries` |
| 0x3C | 4 | i32 | `ptr` | an x86 in-memory pointer slot — ArcNET says always 0, but **nonzero in 2392/2424 shipped files** (B-062, §14.1); ignore |

- `hdr_flags` / `hdr_counters` / `ptr` are serialized runtime fields; a reader must **read and skip** them and
  a writer should emit `0`. Do not treat nonzero values as corruption (a save-embedded script could differ →
  §14 check, B-062). **Measured (§14.1):** `ptr` nonzero in 2392, `hdr_flags` in 1, `hdr_counters` in 45 of
  2424 shipped files, so a writer that must round-trip byte-identically keeps the read values instead of
  emitting `0`.
- `description` is a human label only; the engine keys on the script *number*, not this string.

### 2.2 Entry array
`num_entries` × **`ScriptCondition` (132 bytes each)**, back-to-back, starting at `0x40`. Entry `i` begins at
`0x40 + i*132`. Total file size = `64 + num_entries*132`.

## 3. Condition / action entry structure

### 3.1 `ScriptCondition` — 132 bytes (0x84)
| Offset (in entry) | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0x00 | 4 | i32 | `cond_type` | condition opcode (SCT_*, §5.1) |
| 0x04 | 8 | u8[8] | `cond_op_type[8]` | per-operand **type tag** (SVT_* or SFO_*, §4) |
| 0x0C | 32 | i32[8] | `cond_op_value[8]` | per-operand value (literal, index, or focus selector) |
| 0x2C | 44 | `ScriptAction` | `then` | action run when the condition is **true** (§3.2) |
| 0x58 | 44 | `ScriptAction` | `else` | action run when the condition is **false** |

`4 + 8 + 32 + 44 + 44 = 132`. (ArcNET `ScriptFormatTests.Write_ConditionIs132Bytes`.)

### 3.2 `ScriptAction` — 44 bytes (0x2C)
| Offset (in action) | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0x00 | 4 | i32 | `act_type` | action opcode (SAT_*, §5.2) |
| 0x04 | 8 | u8[8] | `act_op_type[8]` | per-operand type tag (§4) |
| 0x0C | 32 | i32[8] | `act_op_value[8]` | per-operand value |

`4 + 8 + 32 = 44`.

- **Empty slot convention:** `cond_type == True(0)` with all operands zero **and** both actions
  `DoNothing(0)` with all operands zero ⇒ the entry is an **unused attachment slot** (ArcNET `ScriptDumper`
  skips it). Most real scripts have many empty slots and a few active ones (§7).
- The opcode fields are `i32` on disk even though all defined opcode values fit a byte; ArcNET exposes a
  byte-width enum but reads the full i32 (reject/flag values that do not fit a byte → §14).

## 4. Operands — type tag + value

Every condition and every action carries **8 operand slots**: a 1-byte **type tag** `op_type[j]` and a
4-byte **value** `op_value[j]`, `j = 0..7`. A slot is "used" when `op_type[j] != 0 || op_value[j] != 0` (ArcNET). **B-062 (§14.1 check 5):** shipped
files leave unused slots with non-enum tags (up to 0xFF, often 0xCC), so this rule does not find operands on
disk; arity comes from the per-opcode signature (§14.2) and other slots are opaque round-trip bytes.

The type tag is drawn from **two overlapping enums**, and **which one applies is opcode-specific and is not
encoded in the file** (ArcNET `ScriptDumper.FormatOperandType`: "the engine uses the same byte field for
both; context determines interpretation"):

- **SVT_* — value type** (`ScriptValueType`, how to read `op_value` as a scalar):
  | Val | SVT | Meaning |
  |---|---|---|
  | 0 | `COUNTER` | one of the per-attachment **counters** (object-local, §6) |
  | 1 | `GLOBAL_VAR` | index into the engine's **global numeric variables** |
  | 2 | `LOCAL_VAR` | index into a **local numeric variable** (script-scope, §6) |
  | 3 | `NUMBER` | literal immediate (the value *is* the number) |
  | 4 | `GLOBAL_FLAG` | index into the engine's **global boolean flags** |
  | 5 | `PC_VAR` | index into a **per-PC numeric variable** |
  | 6 | `PC_FLAG` | index into a **per-PC boolean flag** |
- **SFO_* — focus object** (`ScriptFocusObject`, which object(s) the operand selects): `0 Triggerer`,
  `1 Attachee`, `2 EveryFollower`, `3 AnyFollower`, `4 EveryoneInParty`, `5 AnyoneInParty`,
  `6 EveryoneInTeam`, `7 AnyoneInTeam`, `8 EveryoneInVicinity`, `9 AnyoneInVicinity`, `10 CurrentLoopedObject`,
  `11 LocalObject`, `12 ExtraObject`, `13 EveryoneInGroup`, `14 AnyoneInGroup`, `15 EverySceneryInVicinity`,
  `16 AnySceneryInVicinity`, `17 EveryContainerInVicinity`, `18 AnyContainerInVicinity`,
  `19 EveryPortalInVicinity`, `20 AnyPortalInVicinity`, `21 Player`, `22 EveryItemInVicinity`,
  `23 AnyItemInVicinity`.

Because SVT is `0..6` and SFO is `0..23`, a tag `≤6` is ambiguous on its own. **The per-opcode operand
layout — which slots are value operands (SVT) vs object operands (SFO), and what each slot *means* — is the
central unknown of this spike (`B-062`).** ArcNET itself does not resolve it: it stores the raw `(type,value)`
pairs and the decoder is correct for byte round-trips regardless. An interpreting VM must carry a per-opcode
**operand signature table** (built by observation + the Eventscripts.rtf/editor docs); until that table is
pinned, treat any un-modelled slot as opaque and **do not guess** its scope.

## 5. Opcode tables

Opcode **numbers and names** below are facts from ArcNET's enums (SCT_*/SAT_*). **Effects are plain-words
summaries inferred from the opcode name + the engine module names (FINDINGS §3) and are `UNVERIFIED` until
observed under Proton / cross-checked on user data (B-062).** Operand counts/positions are **not** fixed by
ArcNET (§4) and are omitted here; they are part of B-062's signature table.

### 5.1 Condition opcodes (`SCT_*`, `cond_type`)
| # | Name | Effect (plain words — UNVERIFIED unless noted) |
|---|---|---|
| 0 | `True` | always true (the empty/default condition) |
| 1 | `Daytime` | true during in-game daytime |
| 2 | `HasGold` | focus object has ≥ an amount of gold |
| 3 | `LocalFlag` | a local flag (script-scope) is set |
| 4 | `Eq` | two operands are equal |
| 5 | `Le` | operand ≤ operand |
| 6 | `PcQuestState` | a PC's quest is in a given state |
| 7 | `GlobalQuestState` | a global quest is in a given state |
| 8 | `ObjHasBless` | object has a named blessing |
| 9 | `ObjHasCurse` | object has a named curse |
| 10 | `ObjMetPcBefore` | object has met the PC before |
| 11 | `ObjHasBadAssociates` | object's reputation/associates are bad |
| 12 | `ObjIsPolymorphed` | object is polymorphed |
| 13 | `ObjIsShrunk` | object is shrunk |
| 14 | `ObjHasBodySpell` | object is under a body spell |
| 15 | `ObjIsInvisible` | object is invisible |
| 16 | `ObjHasMirrorImage` | object has mirror-image active |
| 17 | `ObjHasItemNamed` | object carries a named item |
| 18 | `IsFollowingPc` | object is following the PC (ArcNET enum text is the truncated `ollowingPc`; read as `IsFollowingPc` — confirm B-062) |
| 19 | `ObjIsMonsterOfType` | object is a monster of a given type |
| 20 | `ObjIsNamed` | object has a given name id |
| 21 | `ObjIsWieldingItem` | object is wielding a given item |
| 22 | `ObjIsDead` | object is dead |
| 23 | `ObjHasMaxFollowers` | object is at its follower cap |
| 24 | `ObjCanOpenContainer` | object can open a container |
| 25 | `ObjHasSurrendered` | object has surrendered |
| 26 | `ObjIsInDialog` | object is currently in dialog |
| 27 | `ObjIsSwitchedOff` | object is switched off/disabled |
| 28 | `ObjCanSeeObj` | object can see another object (LOS, SA-13) |
| 29 | `ObjCanHearObj` | object can hear another object |
| 30 | `ObjIsInvulnerable` | object is invulnerable |
| 31 | `ObjIsInCombat` | object is in combat |
| 32 | `ObjIsAtLocation` | object is at a map location |
| 33 | `ObjHasReputation` | object has a given reputation |
| 34 | `ObjWithinRange` | object is within range of another |
| 35 | `ObjIsInfluencedBySpell` | object is under a named spell |
| 36 | `ObjIsOpen` | container/portal is open |
| 37 | `ObjIsAnimal` | object is an animal |
| 38 | `ObjIsUndead` | object is undead |
| 39 | `ObjJilted` | object has been jilted (romance state) |
| 40 | `RumorKnown` | a rumor is known |
| 41 | `RumorQuelled` | a rumor is quelled |
| 42 | `ObjIsBusted` | lock/portal has been busted |
| 43 | `GlobalFlag` | a global flag is set |
| 44 | `CanOpenPortal` | object can open a portal |
| 45 | `SectorIsBlocked` | a sector is blocked (SA-05) |
| 46 | `MonstergenDisabled` | monster generation is disabled |
| 47 | `Identified` | item is identified |
| 48 | `KnowsSpell` | object knows a spell (SA-09) |
| 49 | `MasteredSpellCollege` | object has mastered a spell college |
| 50 | `ItemsAreBeingRewielded` | the "re-wield items" pass is running |
| 51 | `Prowling` | object is prowling/stealthed |
| 52 | `WaitingForLeader` | follower is waiting for its leader |

### 5.2 Action opcodes (`SAT_*`, `act_type`)
Flow control: `0 DoNothing`, `1 ReturnAndSkipDefault` (stop, suppress the engine's default handler),
`2 ReturnAndRunDefault` (stop, let the default handler run), `3 Goto` (jump to another entry),
`18 LoopFor` / `19 LoopEnd` / `20 LoopBreak` (iterate a focus-object set, §4 SFO), `5 RemoveThisScript`,
`6 ChangeThisScriptToScript`, `7 CallScript`, `54 CallScriptIn` (delayed), `55 CallScriptAt`,
`81 CallScriptEx`, `99 ChangeScript`, `125 RemoveScriptCall`.

Full table (number → name → plain-words effect, **UNVERIFIED** unless noted):
| # | Name | Effect |
|---|---|---|
| 0 | `DoNothing` | no-op (default action) |
| 1 | `ReturnAndSkipDefault` | end script, suppress engine default behaviour for this attachment point |
| 2 | `ReturnAndRunDefault` | end script, allow engine default behaviour |
| 3 | `Goto` | continue at another entry index |
| 4 | `Dialog` | start a dialog (`.dlg`) — the bridge to §9 |
| 5 | `RemoveThisScript` | detach this script from the object |
| 6 | `ChangeThisScriptToScript` | replace this attachment with another script number |
| 7 | `CallScript` | call another script synchronously |
| 8 | `SetLocalFlag` | set a local flag (§6) |
| 9 | `ClearLocalFlag` | clear a local flag |
| 10 | `AssignNum` | assign a number to a var/counter |
| 11 | `Add` | add |
| 12 | `Subtract` | subtract |
| 13 | `Multiply` | multiply |
| 14 | `Divide` | integer divide |
| 15 | `AssignObj` | assign an object reference (to a local/extra object slot, §4 SFO 11/12) |
| 16 | `SetPcQuestState` | set a PC quest state |
| 17 | `SetQuestGlobalState` | set a global quest state |
| 18 | `LoopFor` | begin a loop over a focus-object set |
| 19 | `LoopEnd` | end of loop body |
| 20 | `LoopBreak` | break out of the loop |
| 21 | `CritterFollow` | make a critter follow |
| 22 | `CritterDisband` | disband a follower |
| 23 | `FloatLine` | float a text line (by message number) above the object |
| 24 | `PrintLine` | print a text line to the message log |
| 25 | `AddBlessing` | add a blessing |
| 26 | `RemoveBlessing` | remove a blessing |
| 27 | `AddCurse` | add a curse |
| 28 | `RemoveCurse` | remove a curse |
| 29 | `GetReaction` | read a reaction value |
| 30 | `SetReaction` | set a reaction value |
| 31 | `AdjustReaction` | adjust a reaction value |
| 32 | `GetArmor` | read an armor value |
| 33 | `GetStat` | read a stat |
| 34 | `GetObjectType` | read an object's type |
| 35 | `AdjustGold` | add/remove gold |
| 36 | `Attack` | order an attack |
| 37 | `Random` | pick a random number (must use the engine's deterministic PRNG, §11) |
| 38 | `GetSocialClass` | read social class |
| 39 | `GetOrigin` | read a critter's origin/background |
| 40 | `TransformAttacheeIntoBasicPrototype` | re-prototype the attached object |
| 41 | `TransferItem` | move an item between objects |
| 42 | `GetStoryState` | read the story state |
| 43 | `SetStoryState` | set the story state |
| 44 | `Teleport` | teleport an object |
| 45 | `SetDayStandpoint` | set a critter's day standpoint (schedule) |
| 46 | `SetNightStandpoint` | set a critter's night standpoint |
| 47 | `GetSkill` | read a skill level |
| 48 | `CastSpell` | cast a spell (SA-09) |
| 49 | `MarkMapLocation` | mark a world-map location |
| 50 | `SetRumor` | set a rumor known |
| 51 | `QuellRumor` | quell a rumor |
| 52 | `CreateObject` | spawn an object by prototype |
| 53 | `SetLockState` | lock/unlock |
| 54 | `CallScriptIn` | call a script after a delay (TimeEvent, SA-12) |
| 55 | `CallScriptAt` | call a script at a map location |
| 56 | `ToggleState` | toggle a boolean object state |
| 57 | `ToggleInvulnerability` | toggle invulnerability |
| 58 | `Kill` | kill an object |
| 59 | `ChangeArtNum` | change the object's art id (SA-02) |
| 60 | `Damage` | deal damage |
| 61 | `CastSpellOn` | cast a spell on a target |
| 62 | `ActionPerformAnimation` | play an animation |
| 63 | `GiveQuestXp` | grant quest XP |
| 64 | `WrittenUiStartBook` | open the book UI (written item) |
| 65 | `WrittenUiStartImage` | open the image UI |
| 66 | `CreateItem` | create an item |
| 67 | `ActionWaitForLeader` | follower waits for leader |
| 68 | `Destroy` | destroy an object |
| 69 | `ActionWalkTo` | walk to a location |
| 70 | `GetWeaponType` | read a weapon type |
| 71 | `DistanceBetween` | compute distance between objects |
| 72 | `AddReputation` | add a reputation |
| 73 | `RemoveReputation` | remove a reputation |
| 74 | `ActionRunTo` | run to a location |
| 75 | `HealHp` | heal hit points |
| 76 | `HealFatigue` | heal fatigue |
| 77 | `AddEffect` | add a status effect |
| 78 | `RemoveEffect` | remove a status effect |
| 79 | `ActionUseItem` | use an item |
| 80 | `GetMagictechAdjustment` | read a MagicTech adjustment (SA-09) |
| 81 | `CallScriptEx` | call a script (extended args) |
| 82 | `PlaySound` | play a sound |
| 83 | `PlaySoundOn` | play a sound on an object |
| 84 | `GetArea` | read the current area |
| 85 | `QueueNewspaper` | queue a newspaper story |
| 86 | `FloatNewspaperHeadline` | float a newspaper headline |
| 87 | `PlaySoundScheme` | play an ambient sound scheme |
| 88 | `ToggleOpenClosed` | toggle open/closed |
| 89 | `GetFaction` | read a faction |
| 90 | `GetScrollDistance` | read the scroll distance (SA-12) |
| 91 | `GetMagictechAdjustmentEx` | read a MagicTech adjustment (extended) |
| 92 | `Rename` | rename an object |
| 93 | `ActionBecomeProne` | make a critter go prone |
| 94 | `SetWrittenStart` | set a written item's start page |
| 95 | `GetLocation` | read an object's location |
| 96 | `GetDaySinceStartup` | read in-game days elapsed |
| 97 | `GetCurrentHour` | read the current hour |
| 98 | `GetCurrentMinute` | read the current minute |
| 99 | `ChangeScript` | change the attached script |
| 100 | `SetGlobalFlag` | set a global flag (§6) |
| 101 | `ClearGlobalFlag` | clear a global flag |
| 102 | `FadeAndTeleport` | fade out, teleport, fade in |
| 103 | `Fade` | screen fade |
| 104 | `PlaySpellEyeCandy` | play a spell visual effect |
| 105 | `GetHoursSinceStartup` | read in-game hours elapsed |
| 106 | `ToggleSectorBlocked` | toggle a sector's blocked state |
| 107 | `GetHitPoints` | read hit points |
| 108 | `GetFatiguePoints` | read fatigue |
| 109 | `ActionStopAttacking` | stop attacking |
| 110 | `ToggleMonsterGenerator` | enable/disable a monster generator |
| 111 | `GetArmorCoverage` | read armor coverage |
| 112 | `GiveSpellMasteryInCollege` | grant spell-college mastery |
| 113 | `UnfogTownmap` | reveal the town map |
| 114 | `StartWrittenUi` | open the written-item UI |
| 115 | `ActionTryToSteal100Coins` | attempt to steal 100 coins |
| 116 | `StopSpellEyeCandy` | stop a spell visual effect |
| 117 | `GrantOneFatePoint` | grant one fate point |
| 118 | `CastFreeSpell` | cast a spell with no fatigue cost |
| 119 | `SetPcQuestUnbotched` | mark a PC quest un-botched |
| 120 | `PlayScriptEyeCandy` | play a script-defined visual effect |
| 121 | `ActionCastUnresistableSpell` | cast an unresistable spell |
| 122 | `ActionCastFreeUnresistableSpell` | cast a free unresistable spell |
| 123 | `TouchArt` | preload/touch an art id |
| 124 | `StopScriptEyeCandy` | stop a script visual effect |
| 125 | `RemoveScriptCall` | cancel a pending script call |
| 126 | `DestroyItemNamed` | destroy a named item |
| 127 | `ToggleItemInventoryDisplay` | toggle an item's inventory visibility |
| 128 | `HealPoison` | cure poison |
| 129 | `StartSchematicUi` | open the schematic UI |
| 130 | `StopSpell` | stop a maintained spell |
| 131 | `QueueSlide` | queue an end-game/story slide |
| 132 | `EndGameAndPlaySlides` | end the game, play slides |
| 133 | `SetRotation` | set an object's facing |
| 134 | `SetFaction` | set a faction |
| 135 | `DrainCharges` | drain item charges |
| 136 | `CastUnresistableSpell` | cast an unresistable spell |
| 137 | `AdjustStat` | adjust a stat |
| 138 | `ApplyUnresistableDamage` | apply damage that ignores resistance |
| 139 | `SetAutolevelScheme` | set an NPC's autolevel scheme |
| 140 | `SetDayStandpointEx` | set a day standpoint (extended) |
| 141 | `SetNightStandpointEx` | set a night standpoint (extended) |

Values outside these ranges (SCT > 52, SAT > 141) are **unknown opcodes** → the VM must stop and surface a
note (never guess), exactly as the PRO reader stops on an unknown bit (SA-04 §4). Candidate unknowns are a
B-062 output.

## 6. Variable scopes & counters (where state lives)
The VM touches six storage scopes (the SVT_* tags, §4) plus a program-counter-like entry index:

| Scope | Operand tag | Lives in | Persistence | Set/clear/test opcodes |
|---|---|---|---|---|
| **Local counters** | SVT `COUNTER` (0) | the object's **script attachment** record (`GameObjectScript.Counters`, §7) — a packed `u32` (four 1-byte counters, UNVERIFIED packing → B-062) | per object instance (saved with the object) | `AssignNum`/`Add`/… |
| **Local flags** | (indexed by `LocalFlag`/`SetLocalFlag`/`ClearLocalFlag`) | script-/object-local flag bits; likely the same per-attachment counter word used as a bitfield (UNVERIFIED → B-062) | per object instance | `SCT LocalFlag(3)`, `SAT SetLocalFlag(8)`/`ClearLocalFlag(9)` |
| **Local vars** | SVT `LOCAL_VAR` (2) | script-scope numeric temporaries | execution/instance scope (UNVERIFIED → B-062) | `AssignNum`/arithmetic |
| **Global vars** | SVT `GLOBAL_VAR` (1) | engine global numeric table | whole save | arithmetic opcodes |
| **Global flags** | SVT `GLOBAL_FLAG` (4) | engine global flag table | whole save | `SCT GlobalFlag(43)`, `SAT SetGlobalFlag(100)`/`ClearGlobalFlag(101)` |
| **PC vars / PC flags** | SVT `PC_VAR` (5) / `PC_FLAG` (6) | per-PC state | per character | quest/arithmetic opcodes |
| **Program counter** | — | the entry index being executed | transient per run | `Goto(3)`, `LoopFor/End/Break` |

- **Quest state** is a distinct keyed store (`PcQuestState`/`GlobalQuestState` conditions; `SetPcQuestState`/
  `SetQuestGlobalState`/`SetPcQuestUnbotched` actions) — details in SA-14.
- `hdr_flags`/`hdr_counters` in the file header (§2.1) are the *runtime* mirror of this state and are `0` on
  disk; durable local state rides on the **object's** 12-byte attachment, not in the `.scr` file. This matters
  for saves (SA-17): the `.scr` is read-only content; per-instance script state is object state.
- The exact index spaces (how many global flags/vars, PC flags/vars, the counter packing, and whether
  "local var" is per-run or per-instance) are **UNVERIFIED → B-062**.

## 7. Triggers & attachment points — how the engine calls a script

### 7.1 Attachment points (`SAP_*`)
36 attachment points (0..35) name *when* a script runs. ArcNET's `ScriptDumper` interprets the `.scr` **entry
array as indexed by attachment point** (entry `i` is the behaviour for point `i`); corroborated by the
terra-arcanum "36 attachment points" docs.

| # | SAP | # | SAP | # | SAP |
|---|---|---|---|---|---|
| 0 | `Examine` | 12 | `Dying` | 24 | `WieldOn` |
| 1 | `Use` | 13 | `EnterCombat` | 25 | `WieldOff` |
| 2 | `Destroy` | 14 | `ExitCombat` | 26 | `CritterHits` |
| 3 | `Unlock` | 15 | `StartCombat` | 27 | `NewSector` |
| 4 | `Get` | 16 | `EndCombat` | 28 | `RemoveItem` |
| 5 | `Drop` | 17 | `BuyObject` | 29 | `LeaderSleeping` |
| 6 | `Throw` | 18 | `Resurrect` | 30 | `Bust` |
| 7 | `Hit` | 19 | `Heartbeat` | 31 | `DialogOverride` |
| 8 | `Miss` | 20 | `LeaderKilling` | 32 | `Transfer` |
| 9 | `Dialog` | 21 | `InsertItem` | 33 | `CaughtThief` |
| 10 | `FirstHeartbeat` | 22 | `WillKos` | 34 | `CriticalHit` |
| 11 | `CatchingThiefPc` | 23 | `TakingDamage` | 35 | `CriticalMiss` |

### 7.2 Object → script attachment (`GameObjectScript`, 12 bytes)
An object (PRO/MOB, SA-04/SA-05) carries a **`ScriptArray`** property (SA-04 §3 lists its element size as
**12 bytes** — this is that element). Each element:

| Offset | Size | Type | Field | Notes |
|---|---|---|---|---|
| 0x00 | 4 | u32 | `counters` | packed per-attachment local counters/flags (§6) |
| 0x04 | 4 | i32 | `flags` | per-attachment flags (UNVERIFIED semantics → B-062) |
| 0x08 | 4 | i32 | `script_id` | **script number** to run (0 ⇒ no script) |

(ArcNET `GameObjectScript`.) An element with `script_id==0 && flags==0 && counters==0` is empty. The array is
indexed by attachment point: `ScriptArray[sap]` says which script number fires on point `sap`, and carries
that attachment's durable counters. So the full call chain is:

```
engine fires point P on object O
  → s = O.ScriptArray[P].script_id           (0 ⇒ nothing)
  → load script number s  (VFS → .scr, SA-01)
  → run s's entry for point P  (entry[P] per §7.1 indexing)
      → evaluate cond_type(operands); run then / else action
      → operands resolve against O's counters (O.ScriptArray[P].counters), globals, the PC, and the
        focus objects (SFO_*) relative to the triggerer/attachee
  → action return code (ReturnAndSkipDefault / ReturnAndRunDefault) decides whether O's default
    engine behaviour for P also runs
```

- **Triggerer vs attachee:** SFO `Triggerer(0)` is whoever caused the event (often the PC); `Attachee(1)` is
  `O` itself. Most object queries use these two.
- Whether the `.scr` entry index is strictly `== sap` for every file, or whether some scripts pack entries
  differently (and how the terra-arcanum "5-byte attachment bitmask" relates to ArcNET's flat array), is
  **UNVERIFIED → B-062** (the two source models differ; see §15).
- A map/sector can be an "object" that owns scripts too (FINDINGS §3 lists `sector`, `location`); point
  `NewSector(27)` fires on area entry.

## 8. Script behaviour flags (`SF_*`, field at 0x30)
| Bit | Value | Name | Meaning |
|---|---|---|---|
| 0 | 0x0001 | `NonmagicalTrap` | script is a non-magical trap |
| 1 | 0x0002 | `MagicalTrap` | script is a magical trap |
| 2 | 0x0004 | `AutoRemoving` | trap auto-removes after triggering |
| 3 | 0x0008 | `DeathSpeech` | NPC has a death speech |
| 4 | 0x0010 | `SurrenderSpeech` | NPC has a surrender speech |
| 5 | 0x0020 | `RadiusTwo` | trigger radius = 2 tiles |
| 6 | 0x0040 | `RadiusThree` | trigger radius = 3 tiles |
| 7 | 0x0080 | `RadiusFive` | trigger radius = 5 tiles |
| 8 | 0x0100 | `TeleportTrigger` | script is a teleport trigger |

(ArcNET `ScriptFlags`.) These pair with the `TRAP` module (FINDINGS §3) and the trap/teleport attachment
behaviour. Bits above 8 are unused by ArcNET → flag if seen (§14).

## 9. How DLG lines reference scripts
`.dlg` is a **plain-text** table (cp1252), **not** compiled opcodes. ArcNET `DialogFormat` reads each entry as
**7 brace-delimited fields**:
```
{num}{str}{gender}{iq}{conditions}{response_val}{actions}
```
| Field | Meaning |
|---|---|
| `num` | entry id (entries sorted ascending at load) |
| `str` | the reply/option text |
| `gender` | NPC line: alternate female text; PC option: a gender integer |
| `iq` | `0` ⇒ NPC reply line; `>0` ⇒ PC option requiring ≥ that Intelligence |
| `conditions` | **expression string** gating availability (`""` ⇒ always) |
| `response_val` | next `num` to jump to (`0` ends the conversation) |
| `actions` | **expression string** run when the entry is chosen |

The `conditions`/`actions` fields are **Arcanum's inline scripting-DSL expressions** (ArcNET: "treat as an
opaque string"), a *source-level* language **distinct from** the compiled `.scr` opcodes in §5. The two
systems connect in two directions:

1. **`.scr` → `.dlg`:** the `Dialog` action (`SAT 4`) and the `Dialog(9)`/`DialogOverride(31)` attachment
   points start a conversation; an operand selects the **`.dlg` number** (and usually a starting line).
2. **`.dlg` → effects:** a chosen line's `actions`/`conditions` expressions call into the same primitives the
   `.scr` opcodes expose (quests, flags, gold, reactions, follower join/disband, spells, …) — i.e. the DLG DSL
   is a text front-end over the same game state (§6).

The **DLG expression grammar** (operators, function names, how it maps onto the §5 primitives) is **out of
scope here → SA-07 (`fmt-dlg.md`)**; this section only pins the link and the 7-field record so SA-07 can build
on it. Mapping each DLG function to its §5 opcode is a B-062/SA-07 cross-reference.

## 10. UAP / HighRes differences
- The `.scr` **container format is unchanged** by UAP 2.0.2 / HighRes 1.5: UAP ships **more** scripts and
  patches object **script attachments** (changed `script_id`/flags in prototypes, SA-04 §6 `ProtoFieldPatch`),
  but does not add on-disk fields to the `.scr` record. Read UAP scripts **as installed** (D-008/D-021).
- UAP's additional opcodes: if the Race Mod / beta content introduced **new** SCT_*/SAT_* numbers beyond §5,
  they appear as unknown opcodes (§5 stop rule) → enumerate them in B-062 before extending the tables (same
  discipline as the PRO wire-type table, SA-04 P1). Not assumed here.
- arcanum-ce is **not** a reference (D-003); any opcode value seen only there is not admitted.

## 11. VIM1S lean impl notes (per perf-budget.md, D-034/D-036)
- A `.scr` is tiny (`64 + n*132` bytes; a full 36-slot script ≈ 4.8 KB). **Decode on demand** by script number
  (VFS → inflate → parse), cache the parsed table in the generic decoded-asset LRU (`arc_cache`, D-047, keyed
  by script-number id); never preload the whole script set. Parsed scripts are small enough to stay resident
  within the byte budget, but account for them in the same budget (D-034).
- The interpreter is **pure integer/byte work** — no FPU, no per-tick heap. Evaluate one condition + one
  action tree per fired attachment point; loops (`LoopFor`) iterate a bounded focus-object set (cap the node
  budget like the co-op BFS, D-040) so a script can't stall the 16.6 ms tick (perf-budget CPU row).
- **Determinism (D-025/D-026):** `Random(37)` and any time-based opcode (`GetCurrentHour`, `CallScriptIn`)
  must read the engine's **integer, seeded** PRNG / fixed-ms clock (B-008/SA-12), never `rand()`/wall time, so
  the sim trace stays bit-identical across x86_64/aarch64. The VM is on the logic path — keep it float-free.
- Durable script state is **object state** (§6/§7.2), not file state: load `.scr` read-only (mmap-safe,
  SA-01); write-back of per-instance counters belongs to the save layer (SA-17), not the script reader.
- Unknown opcode / un-modelled operand ⇒ **stop and surface a note** (never guess) — bounded, logged, and fed
  to B-062; mirrors SA-04 §4's fail-safe.

## 12. Worked example — one synthetic `.scr` decoded by hand
All values **invented**, derived only from §2–§8 (no game data). A trap on a door: on **Use**, if local flag
2 is already set it floats a "nothing happens" line; otherwise it sets local flag 2 (springs once). Two
entries so the attachment-point indexing is visible: entry 0 = `Examine` (empty slot), entry 1 = `Use`.

`description = "door trap"`, `flags = NonmagicalTrap|AutoRemoving = 0x0005`, `num_entries = 2`.
File size = `64 + 2*132 = 328` bytes (`0x148`).

```
off    bytes                                            meaning
0x00   00 00 00 00                                      hdr_flags   = 0 (runtime; 0 on disk)
0x04   00 00 00 00                                      hdr_counters= 0
0x08   64 6f 6f 72 20 74 72 61 70 00                    description "door trap\0"
0x12   00 ×30                                           description zero-pad (to 40 B, ends 0x2F)
0x30   05 00 00 00                                      flags = 0x0005 (NonmagicalTrap|AutoRemoving)
0x34   02 00 00 00                                      num_entries = 2
0x38   02 00 00 00                                      max_entries = 2
0x3C   00 00 00 00                                      ptr = 0
--- entry[0] @ 0x40 = attachment point 0 (Examine): EMPTY SLOT ---
0x40   00 ×132                                          cond_type=True(0), no operands,
                                                        then=DoNothing(0), else=DoNothing(0)  → unused
--- entry[1] @ 0xC4 = attachment point 1 (Use) ---
0xC4   03 00 00 00                                      cond_type = 3  (SCT_LocalFlag)
0xC8   03 00 00 00 00 00 00 00                          cond_op_type[8]: [0]=SVT_NUMBER(3), rest 0
0xD0   02 00 00 00                                      cond_op_value[0] = 2   (test local flag #2)
0xD4   00 ×28                                           cond_op_value[1..7] = 0
       --- then-action @ 0xF0 ---
0xF0   17 00 00 00                                      act_type = 23  (SAT_FloatLine)
0xF4   03 00 00 00 00 00 00 00                          act_op_type[8]: [0]=SVT_NUMBER(3), rest 0
0xFC   64 00 00 00                                      act_op_value[0] = 100  (float message #100)
0x100  00 ×28                                           act_op_value[1..7] = 0
       --- else-action @ 0x11C ---
0x11C  08 00 00 00                                      act_type = 8   (SAT_SetLocalFlag)
0x120  03 00 00 00 00 00 00 00                          act_op_type[8]: [0]=SVT_NUMBER(3), rest 0
0x128  02 00 00 00                                      act_op_value[0] = 2    (set local flag #2)
0x12C  00 ×28                                           act_op_value[1..7] = 0
                                                        (entry[1] ends at 0x147; EOF = 0x148)
```
**Decoded meaning:** script "door trap", a non-magical auto-removing trap. On `Examine` — nothing. On `Use`:
`if LocalFlag[2] then FloatLine(100) else SetLocalFlag[2]`. `LocalFlag[2]` is read from the using object's
attachment counters (§6/§7.2); `FloatLine(100)` floats message #100 from the object's associated `.mes`
(SA-03). *Operand positions here are illustrative — the exact per-opcode operand slots are the B-062 signature
table (§4); the byte layout, sizes, offsets, opcode numbers and scopes are facts.*

## 13. Implementer acceptance tests (synthetic fixtures — no game data)
Author these byte buffers in a unit test; all values invented, derived only from §2–§8.

**T-SCR-1 — empty script (header only).** `description="test"`, `flags=None`, `num_entries=0`. 64 bytes.
Expect: parse OK, 0 entries, `description=="test"`, `flags==0`, and the fixed prefix is exactly 64 bytes
(entries begin at `0x40`).

**T-SCR-2 — description NUL handling.** (a) first byte `0x00` then garbage ⇒ `description==""`. (b) `"Bates\0Gu…"`
⇒ `description=="Bates"` (stops at first NUL). (c) a full 40 non-NUL bytes ⇒ all 40 preserved. (ArcNET
`ScriptFormatTests`.)

**T-SCR-3 — one condition entry is exactly 132 bytes.** `num_entries=1`, one `ScriptCondition`
{`cond_type=3`, then `act_type=7`, else `act_type=7`}. Assert total file size `== 64 + 132` and that the entry
sub-offsets are condition `+0x00`, then-action `+0x2C`, else-action `+0x58`.

**T-SCR-4 — the §12 "door trap" fixture.** Build the exact 328-byte buffer in §12. Assert: `flags==0x0005`,
`num_entries==2`; entry[0] is the empty-slot pattern (True/DoNothing/DoNothing, all operands 0); entry[1]
`cond_type==LocalFlag(3)` with `op_type[0]==SVT_NUMBER` & `op_value[0]==2`, then `FloatLine(23)` op_value0==100,
else `SetLocalFlag(8)` op_value0==2. Round-trip (write) reproduces the buffer byte-for-byte (`max_entries`
written `== num_entries`, `ptr==0`).

**T-SCR-5 — runtime-scratch fields round-trip.** Set `hdr_flags=0xDEAD`, `hdr_counters=0xBEEF`; assert they
read back and that a writer defaulting them to 0 still parses (they are read-and-skip, §2.1).

**T-SCR-6 — unknown opcode is a clean stop, not a guess.** An entry with `cond_type=9999` (or `act_type=9999`)
must parse structurally (still 132 bytes) but the *interpreter* flags it as unknown and halts that entry with
a note (no out-of-range table read), per §5.

**T-SCR-7 — truncation/corruption.** A buffer whose `num_entries` claims more entries than the bytes provide,
or that ends mid-entry, must raise a clean bounds error (never over-read), matching the other `src/fmt`
readers (D-044).

**T-DLG-1 — DLG 7-field record (for the §9 link).** Text `{1}{Hello.}{}{0}{}{5}{}` then `{5}{Bye.}{}{0}{}{0}{}`
⇒ two entries, sorted by `num`; entry 1 `iq==0` (NPC line), `response_val==5`; entry 5 `response_val==0`
(ends). Conditions/actions empty strings pass through verbatim. (ArcNET `DialogFormat`.)

## 14. Aggregate checks to run on the user's Mac data (B-062)
Run on the Mac where the scripts live (`~/arcanum-native-port-data/`, DAT archives + loose dirs) with a
throwaway `/tmp` script kept **outside the repo**; emit **only** the aggregates below (counts / histograms /
size distributions) — **never `.scr`/`.dlg` bytes, text, or operand values into git**. Each check validates a
claim above.
1. **Header / size accounting** — for every `.scr`, assert size `== 64 + num_entries*132` and that the fixed
   prefix parses; report parse failures (**expect 0**) and byte-accounting mismatches (**expect 0**). (§2)
2. **`ptr` / `hdr_*`** — histogram `ptr`, `hdr_flags`, `hdr_counters` across all files; expect `ptr==0` and
   `hdr_*==0` on disk (§2.1). Report any nonzero (e.g. scripts embedded in saves).
3. **Entry count** — histogram of `num_entries`; test whether it is a fixed value (e.g. 36 = one per
   attachment point) or variable (resolves the §7 indexing question). Report min/max/distinct.
4. **Opcode census** — histogram of every `cond_type` (SCT) and `act_type` (SAT) used; flag any value outside
   §5.1/§5.2 (candidate UAP/unknown opcodes → table extension, cross-checked, never auto-added).
5. **Operand-tag census** (resolves the §4 central unknown) — per `(opcode, slot)`, histogram the `op_type`
   byte and whether `op_value` looks like a literal vs a small index; this is the raw material for the
   per-opcode operand **signature table**. Report distinct `(opcode,slot,op_type)` tuples only (no values).
6. **Flags** — histogram of `SF_*` bit combinations; flag any bit > 8 (§8).
7. **Attachment linkage** — over PRO/MOB `ScriptArray` elements (SA-04/SA-05), histogram `script_id` presence
   per attachment-point index, and confirm the array is indexed by SAP (§7.2); report `script_id` values that
   point to a missing `.scr`.
8. **Counter packing** — distinct-value / zero analysis of `GameObjectScript.counters` and `flags` across
   attachments (resolves the §6 local-counter packing).
9. **DLG link** — count `.dlg` files, min/max entry `num`, max field length (feeds SA-07), and how many `.scr`
   `Dialog`/`DialogOverride` operands resolve to an existing `.dlg` (§9).
10. **Size distribution** — min/max/mean `.scr` size (sizing the parsed-script cache, §11).
11. **Candidate agreement** (B-065a follow-up, wired 2026-11-08) — `arcport-fmt census scr` re-derives the
    §14.2 clean-slot classification from its own on-disk `(opcode,slot,op_type)` tuple histogram (check 5)
    using the published rule — clean when ≥ 95 % of the opcode's records carry a tag ≤ 23, `V` when ≥ 95 %
    are also ≤ 6, `F` otherwise, the threshold evaluated exactly in integers — and diffs it against the
    folded candidate table `arc_vm_candidate_signature()`. Emitted as the `check 10` output lines
    (per-opcode agree/differ, per-slot cell taxonomy `VF/FV/Vnone/Fnone/noneV/noneF`, unexercised table
    rows, and bounded `sct/sat <opcode>.<slot> disk>table` mismatch cells) — opcode/slot numbers and class
    letters only, never paths, names or operand values (LEGAL §3). A disagreement is a **data fact**
    reported for the next fold-back (drift between a re-run census and the folded rows), never a tool
    error; the tool-side check is fully covered by the synthetic `scr_census` ctest, and the real-install
    verification run happens automatically at the next Mac census (B-062).

### 14.1 Results — Mac census (B-062, 2026-10-31)

`arcport-fmt census scr|dlg` at main `0a4b2b9` over the Mac reference copy of the install (DAT archives +
loose dirs; aggregates kept outside git, LEGAL §3). Counts only.

1. **Header / size accounting — confirmed.** 2424 `.scr`, 2424 parsed, `parse_fail=0`, `byte_mismatch=0`:
   `size == 64 + num_entries*132` holds for every file (§2 firm). Size min 64 / max 29236 / mean 1378 B.
2. **`ptr` / `hdr_*` — refuted as "always 0".** `ptr` is nonzero in 2392/2424 files on disk;
   `hdr_flags` nonzero in 1, `hdr_counters` nonzero in 45. The loader must ignore/overwrite these on load
   rather than assert zero (§2.1 corrected: "expected 0" withdrawn; meaning of the stored values UNVERIFIED).
3. **Entry count — variable, not one-per-attachment-point.** `num_entries` min 0 / max 221 / mean 10.0;
   2 files have exactly 36, 164 have more than 36, 773 have ≤ 2 (722 have exactly 2). 3185 entries sit at an
   index > 35. Total entries 24128.
4. **Opcode census — in range.** 50 distinct SCT (max 52) and 135 distinct SAT (max 141) used;
   `cond_out_of_range=0`, `act_out_of_range=0`, so no opcode outside §5.1/§5.2 and no UAP-added opcode in this
   install. Actions = 48256 = 2 × entries (one action + one else-action per entry, §3 firm). SAT `4`
   (`dialog_actions`) occurs 1718 times.
5. **Operand-tag census — unused slots are not zeroed.** Over all 8 slots per record, 81033/193024
   condition slot-records (42 %) and 141348/386048 action slot-records (37 %) carry a tag `> 23`, i.e. outside
   both the SVT (0..6) and SFO (0..23) enums; tag `0xCC` alone occurs 1022 (cond) / 3767 (act) times
   (consistent with uninitialised fill). So the §4 "used when `op_type != 0 || op_value != 0`" rule does **not**
   identify operands on disk: operand arity must come from the per-opcode signature (§14.2), and slots beyond
   it are opaque bytes to round-trip, never interpret. Distinct `(opcode,slot,op_type)` tuples: 3023 cond /
   8018 act.
6. **Flags — confirmed.** `SF_*` bits seen: bit0=6, bit1=1, bit2=7, bit3=31, bit4=3, bit8=26 files;
   `unknown_flag_bits=0`, nothing above bit 8 (§8).
7. **Attachment linkage — partial (B-089, D-092).** `arcport-fmt census probe-scrlink` (Mac, B-089 head
   `e61a72f`) over 345837 objects (PRO 1430 / MOB 12773 / SEC 331634): **249387 (72 %) stop decoding before the
   `ScriptArray` bit (bit 31)** — all 1430 PRO, 11327 MOB, 236630 SEC — because of the SA-04 resolver gaps
   (B-082); so this sample is **biased** toward objects whose bitmaps contain no unresolved bit ≤ 31 and is not
   representative of the install. Of the 96450 objects that reached the bit, `ScriptArray` is present in 102
   (MOB 11 / SEC 91 / PRO 0), absent in 96348, malformed 0. Array length: 1→96, 2→5, 3→1 (no array near 36
   elements). Nonzero `script_id` by element index: 0→102, 1→5, 2→1 — every present array has a script at
   index 0. Object types carrying arrays: 7 `(length,type)` cells, length-1 spread over 5 types. Linkage:
   108 `script_id` references checked, **0 point to a missing `.scr`**. Not confirmed: whether index = SAP
   (§7.2) — short arrays with index 0 always set fit either "indexed by SAP, trailing empties trimmed" or a
   packed list; needs B-082 to unblock the other 72 % and a Proton observation (S1b/S1e).
8. **Counter packing — partial (B-089).** Over the same 109 elements (positions 0/1/2 = 102/6/1),
   `counters` is **zero in every element** (1 distinct value); `flags` is zero in 34/102 at position 0
   (21 distinct values) and zero at positions 1/2. So on-disk object attachments carry no packed local-counter
   state in this sample (§6 packing still UNVERIFIED; runtime-only per hypothesis), while `flags` does carry
   per-attachment data whose meaning stays UNVERIFIED. Same B-082 bias as check 7.
   **Re-run after B-082 (D-095, main `8222b65`, outside git `/workspace/arcanum-spike/b082/scrlink.txt`):**
   332544 objects (PRO 1430 / MOB 12773 / SEC 318341); only **239 PRO** still stop before bit 31 (MOB/SEC 0;
   PRO bodies remain misread, `fmt-pro.md` §11.3, so PRO counts are not trusted). `ScriptArray` present in
   **2259** (MOB 1521 / SEC 738 / PRO 0), absent 330046, malformed 0. Length 1→1310, 2→652, 3→222, 4→48, 5→21,
   6→6 (max 6, none near 36). Nonzero `script_id` by index: 0→2102, 1→881, 2→255, 3→65, 4→26, 5→5, 6..35→0.
   Linkage: 3334 refs checked, **2 unresolved** (2 distinct). Counters: zero in 2252/2259 at position 0 (4
   distinct) and nearly all later positions, so a few on-disk attachments do carry nonzero counters; `flags`
   zero in 1844/2259 at position 0 (120 distinct). The earlier "counters all zero" fact does not hold on the full
   sample. Still UNVERIFIED: SAP indexing (index 0 is not always set: 2102 of 2259), counter packing, flag meaning.
9. **DLG link — partial.** 712 `.dlg`, 55109 entries, `num` 0..12054, max field 448 B (details in
   `fmt-dlg.md` §16.1). `.scr` → `.dlg` resolution needs the `Dialog` operand slot (§14.2) — still open.
10. **Size distribution** — min 64 / max 29236 / mean 1378 B (cache sizing, §11).
11. **Candidate signature agreement check (check 10, B-065a follow-up, 2026-11-10):**
    Ran `arcport-fmt census scr` over the real modded install (2424 `.scr` files). Diffing the re-derived on-disk clean-slot classification against the folded candidate table `arc_vm_candidate_signature()` yields **100% agreement**:
    - `cond_ops=50 cond_agree=50 cond_differ=0` (0 opcode discrepancies)
    - `act_ops=135 act_agree=135 act_differ=0` (0 opcode discrepancies)
    - `cond_agree=400 cond_differ=0` (all 50 × 8 = 400 condition slot cells match: 0 VF, 0 FV, 0 Vnone, 0 Fnone, 0 noneV, 0 noneF)
    - `act_agree=1080 act_differ=0` (all 135 × 8 = 1080 action slot cells match: 0 VF, 0 FV, 0 Vnone, 0 Fnone, 0 noneV, 0 noneF)
    - `unexercised table rows: cond=0 act=0` (every opcode in the candidate table is exercised on disk)
    Conclusion: The folded candidate signatures in `arc_vm_candidate_signature()` are mathematically in complete alignment with the on-disk script census.
12. **VFS 2-pass `.scr`/`.dlg` load-by-number + LRU cache census (B-065d follow-up, 2026-11-10):**
    Ran `arcport-fmt census scrvfs` over the real modded install:
    - **Indexing**: 2421 `.scr` script numbers found (`scr_duplicates=3`, `scr_no_number=0`); 710 `.dlg` dialogue numbers found (`dlg_duplicates=2`, `dlg_no_number=0`).
    - **Fetch (2-pass probe)**:
      - `.scr`: total=4842, ok=4842, enoent=0, load_fails=0 (100% load success).
      - `.dlg`: total=1420, ok=1418, enoent=0, load_fails=2 (709 distinct `.dlg` parsed successfully, 2 load fails due to empty/malformed text entries).
    - **Shared `arc_cache` LRU behavior**:
      - `.scr` LRU: hits=2421, misses=2421, inserts=2421, evicts=0, rejects=0, resident=2421, bytes=3,335,484 B (~3.18 MiB, peak 3,335,484 B). Second pass achieved 100% hit rate with zero evictions.
      - `.dlg` LRU: hits=709, misses=711, inserts=709, evicts=0, rejects=0, resident=709, bytes=5,897,188 B (~5.62 MiB, peak 5,897,188 B). Second pass achieved 100% hit rate on all valid dialogues.
    - **Table entries sum**:
      - `.scr`: 2421 parsed, sum=24,095 entries (min 0, max 221).
      - `.dlg`: 709 parsed, sum=55,077 lines/entries (min 0, max 839).

### 14.2 Candidate operand signatures (S1a input, UNVERIFIED)

Derived from the check-5 tuple histogram. A slot is listed as **clean** when ≥ 95 % of its records carry a
tag ≤ 23 (inside an enum); `V` = ≥ 95 % of records also ≤ 6 (SVT-compatible), `F` = tags 7..23 present
(SFO only). In parentheses: the two most common tags with their share. `n` = records of that opcode. A clean
slot is a **candidate** operand only: an all-zero unused slot is indistinguishable from a `COUNTER`/`Triggerer`
operand by tag alone, and low-`n` opcodes over-report clean slots. Opcodes with no clean slot have no
operand that is consistently tagged (unused slots or non-enum operands). Confirm each row under Proton
(S1d) before the VM relies on it (B-065a).

**Folded as candidates into the VM (B-065a, 2026-11-08):** `arc_vm_candidate_signature()`
(`src/script/vm.{c,h}`) carries exactly this table — bitmasks generated mechanically (awk) from these
markdown rows — as a lookup-only tier for hosts (V slot → `ARC_OPK_VALUE`, F slot → `ARC_OPK_FOCUS`);
the firm interpreter never consults it, rows are never auto-promoted, and S1d confirmation (B-062)
remains the gate for promotion.

**Conditions (SCT)**

| SCT | n | clean slots |
|---|---|---|
| 0 | 18524 | — (no clean slot) |
| 1 | 22 | — (no clean slot) |
| 2 | 1 | 0:V(0=100%) 1:V(3=100%) |
| 3 | 442 | 0:V(3=99%,2=0%) |
| 4 | 2414 | 0:V(2=49%,4=37%) 1:V(3=98%,0=1%) |
| 5 | 577 | 0:V(2=70%,0=11%) 1:V(3=72%,2=16%) |
| 6 | 322 | 0:F(21=68%,0=31%) 1:V(3=78%,2=21%) 2:V(3=100%) |
| 7 | 16 | 0:V(3=100%) 1:V(3=100%) |
| 8 | 31 | 0:V(0=100%) 1:V(0=61%,3=38%) 2:V(0=100%) 3:V(0=100%) |
| 9 | 8 | 0:V(0=100%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 5:F(18=100%) 7:V(0=100%) |
| 10 | 27 | 0:V(1=96%,0=3%) 1:F(0=88%,1=3%) |
| 11 | 22 | 0:V(0=100%) |
| 12 | 23 | 0:V(0=100%) 7:V(0=95%,204=4%) |
| 13 | 26 | 0:V(0=96%,10=3%) 7:V(0=96%,204=3%) |
| 14 | 23 | 0:V(0=100%) |
| 15 | 48 | 0:F(0=62%,10=35%) |
| 16 | 2 | 0:V(0=100%) |
| 17 | 91 | 0:F(0=90%,21=4%) 1:V(3=100%) |
| 18 | 130 | 0:F(1=70%,10=15%) 1:F(21=71%,0=26%) |
| 19 | 1 | 0:V(0=100%) 1:V(3=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 20 | 678 | 0:F(10=78%,0=15%) 1:V(3=99%,2=0%) |
| 21 | 98 | 0:F(0=84%,10=6%) 1:V(3=93%,2=6%) |
| 22 | 91 | 0:F(1=72%,10=25%) |
| 23 | 3 | 0:V(0=100%) 3:V(0=100%) 4:V(0=66%,1=33%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 25 | 3 | 0:V(1=100%) 6:F(18=66%,0=33%) 7:V(0=100%) |
| 26 | 21 | 0:F(10=42%,0=23%) |
| 27 | 138 | 0:V(1=97%,10=2%) |
| 28 | 17 | 0:F(1=76%,10=23%) 1:F(0=52%,10=23%) 2:F(0=82%,18=17%) 3:V(0=100%) |
| 29 | 5 | 0:F(10=60%,1=40%) 1:F(0=60%,21=40%) 3:V(0=100%) |
| 30 | 1 | 0:V(1=100%) |
| 31 | 14 | 0:F(1=71%,10=14%) |
| 33 | 36 | 0:F(21=47%,0=38%) 1:V(3=100%) |
| 34 | 9 | 0:F(1=77%,21=22%) 1:V(3=100%) 2:V(3=100%) 3:V(3=100%) |
| 35 | 9 | 0:F(0=55%,12=22%) 1:V(3=100%) |
| 36 | 17 | 0:F(10=76%,1=23%) |
| 37 | 8 | 0:F(10=75%,1=12%) 2:F(0=87%,18=12%) 3:V(0=100%) |
| 38 | 7 | 0:F(10=85%,12=14%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 39 | 22 | 0:V(1=100%) |
| 40 | 9 | 0:F(21=66%,0=33%) 1:V(3=66%,2=33%) 3:V(0=100%) |
| 41 | 3 | 0:V(2=100%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 43 | 18 | 0:V(3=83%,2=16%) |
| 44 | 1 | 0:V(0=100%) 1:V(1=100%) 2:V(3=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 45 | 12 | 0:V(3=100%) 1:V(3=100%) 2:F(0=75%,18=25%) 3:V(0=100%) |
| 46 | 5 | 0:V(3=100%) |
| 47 | 72 | 0:V(1=100%) |
| 48 | 32 | 0:V(0=100%) 1:V(2=100%) 2:V(0=100%) 3:V(0=100%) |
| 49 | 16 | 0:V(0=100%) 1:V(2=100%) 2:V(0=100%) 3:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 50 | 29 | — (no clean slot) |
| 51 | 3 | 0:V(0=100%) 6:F(18=100%) 7:V(0=100%) |
| 52 | 1 | 0:F(10=100%) |

**Actions (SAT)**

| SAT | n | clean slots |
|---|---|---|
| 0 | 23632 | — (no clean slot) |
| 1 | 3486 | — (no clean slot) |
| 2 | 2115 | — (no clean slot) |
| 3 | 5605 | 0:V(3=99%,2=0%) |
| 4 | 1718 | 0:V(3=99%,2=0%) |
| 5 | 290 | 2:F(0=80%,18=14%) 3:V(0=96%,127=2%) |
| 6 | 158 | 0:V(3=100%) |
| 7 | 170 | 0:V(3=100%) 1:V(3=100%) 2:F(0=74%,21=22%) 3:F(1=56%,0=27%) |
| 8 | 109 | 0:V(3=99%,0=0%) |
| 9 | 31 | 0:V(3=100%) |
| 10 | 2330 | 0:V(2=66%,4=25%) 1:V(3=61%,0=31%) |
| 11 | 319 | 0:V(2=43%,1=35%) 1:V(2=41%,1=35%) 2:V(3=77%,1=10%) |
| 12 | 776 | 0:V(2=96%,0=2%) 1:V(2=96%,3=1%) 2:V(3=96%,2=3%) 4:F(0=51%,16=43%) 6:F(0=52%,19=44%) 7:V(0=96%,255=1%) |
| 13 | 68 | 0:V(2=88%,0=11%) 1:V(2=75%,0=20%) 2:V(3=95%,2=4%) |
| 14 | 23 | 0:V(2=86%,0=13%) 1:V(2=73%,0=26%) 2:V(3=78%,2=13%) 3:V(0=95%,127=4%) |
| 15 | 90 | 0:F(1=91%,0=3%) 1:F(0=78%,10=6%) |
| 16 | 210 | 0:F(21=81%,0=17%) 1:V(3=88%,2=11%) 2:V(3=100%) |
| 17 | 7 | 0:V(3=100%) 1:V(3=100%) |
| 18 | 527 | 0:F(8=70%,15=12%) |
| 19 | 533 | — (no clean slot) |
| 20 | 35 | — (no clean slot) |
| 21 | 23 | 0:V(1=95%,10=4%) 1:F(0=69%,10=21%) |
| 22 | 54 | 0:F(1=59%,10=37%) |
| 23 | 622 | 0:V(3=90%,2=7%) 1:V(1=96%,10=3%) |
| 24 | 189 | 0:V(3=96%,0=2%) 1:V(3=99%,0=0%) |
| 25 | 25 | 0:V(0=76%,3=24%) 1:V(0=96%,21=4%) |
| 26 | 29 | 0:V(3=100%) 1:V(0=96%,21=3%) |
| 27 | 10 | 0:V(0=80%,3=20%) 1:F(0=80%,21=20%) 2:F(18=90%,0=10%) 3:V(0=100%) |
| 28 | 8 | 0:V(0=100%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 6:F(18=100%) 7:V(0=100%) |
| 29 | 46 | 0:V(1=97%,10=2%) 1:V(0=95%,21=4%) 2:V(2=97%,0=2%) |
| 30 | 13 | 0:V(1=100%) 1:F(0=92%,21=7%) 2:V(3=92%,2=7%) |
| 31 | 19 | 0:F(1=89%,10=10%) 1:F(0=84%,21=15%) 2:V(3=100%) |
| 32 | 6 | 0:V(0=100%) 1:V(2=100%) |
| 33 | 110 | 0:V(3=99%,0=0%) 1:F(0=76%,10=9%) 2:V(2=93%,0=6%) |
| 34 | 171 | 0:F(0=71%,10=26%) 1:V(2=99%,0=0%) |
| 35 | 2 | 0:V(0=50%,1=50%) 1:V(3=100%) |
| 36 | 113 | 0:F(1=68%,10=28%) 1:F(0=39%,10=32%) |
| 37 | 297 | 0:V(3=100%) 1:V(3=97%,2=2%) 2:V(2=86%,1=9%) |
| 38 | 1 | 0:V(0=100%) 1:V(2=100%) |
| 39 | 2 | 0:V(0=100%) 1:V(2=100%) |
| 40 | 27 | 0:V(3=100%) |
| 41 | 11 | 0:V(3=100%) 1:F(1=72%,0=18%) 2:F(10=36%,21=36%) 3:V(0=90%,3=9%) 6:F(0=90%,18=9%) 7:V(0=100%) |
| 42 | 39 | 0:V(2=92%,0=7%) |
| 43 | 19 | 0:V(3=100%) 3:V(0=100%) |
| 44 | 428 | 0:V(0=96%,21=2%) 1:V(3=100%) 2:V(3=100%) 3:V(3=100%) |
| 45 | 97 | 0:F(1=79%,0=14%) 1:V(3=90%,2=9%) 2:V(3=90%,2=9%) 3:V(0=94%,127=4%) |
| 46 | 87 | 0:F(1=78%,0=14%) 1:V(3=89%,2=10%) 2:V(3=89%,2=10%) |
| 47 | 33 | 0:V(3=100%) 1:F(0=75%,1=18%) 2:V(2=96%,0=3%) |
| 49 | 22 | 0:V(3=100%) 1:F(0=68%,21=31%) 2:F(0=68%,18=31%) 3:V(0=100%) |
| 50 | 23 | 0:V(3=100%) 1:F(0=82%,21=17%) |
| 51 | 2 | 0:V(3=100%) 1:F(21=100%) 2:V(0=100%) 3:V(0=100%) 6:F(18=100%) 7:V(0=100%) |
| 52 | 32 | 0:V(3=78%,2=21%) 1:F(0=56%,1=25%) |
| 53 | 15 | 0:F(1=60%,10=40%) 1:V(3=100%) |
| 54 | 306 | 0:V(3=100%) 1:V(3=100%) 2:F(0=66%,21=15%) 3:F(1=66%,10=16%) 4:V(3=94%,2=5%) |
| 55 | 1 | 0:V(3=100%) 1:V(3=100%) 2:V(0=100%) 3:V(1=100%) 4:V(3=100%) |
| 56 | 231 | 0:V(1=95%,10=3%) |
| 57 | 4 | 0:V(1=100%) 7:V(0=100%) |
| 58 | 35 | 0:F(1=85%,0=8%) |
| 59 | 87 | 0:F(10=71%,1=19%) 1:V(3=98%,0=1%) |
| 60 | 77 | 0:F(12=38%,0=37%) 1:V(2=75%,3=23%) 2:V(3=100%) |
| 61 | 81 | 0:V(3=97%,2=2%) 1:F(0=39%,12=34%) |
| 62 | 7 | 0:V(1=71%,0=28%) 1:V(3=85%,2=14%) 6:F(21=57%,0=28%) 7:V(0=100%) |
| 63 | 1 | 0:V(0=100%) 1:V(3=100%) 2:F(18=100%) 3:V(0=100%) 7:V(0=100%) |
| 64 | 10 | 0:V(3=100%) 1:V(0=100%) |
| 65 | 3 | 0:V(3=100%) 1:V(0=100%) 2:F(0=66%,18=33%) 3:V(0=100%) |
| 66 | 60 | 0:V(3=100%) 1:V(0=48%,1=48%) |
| 68 | 69 | 0:F(1=75%,0=15%) 3:V(0=95%,127=2%) |
| 69 | 33 | 0:V(1=96%,0=3%) 1:V(3=100%) 2:V(3=100%) |
| 70 | 3 | 0:V(1=66%,0=33%) 1:V(2=100%) 6:F(0=66%,21=33%) 7:V(0=100%) |
| 71 | 44 | 0:F(1=72%,21=22%) 1:F(21=47%,10=25%) 2:V(2=100%) |
| 72 | 54 | 0:F(21=57%,0=38%) 1:V(3=88%,2=11%) 3:V(0=98%,127=1%) |
| 73 | 6 | 0:F(21=83%,0=16%) 1:V(3=100%) 2:F(0=50%,18=50%) 3:V(0=100%) |
| 74 | 36 | 0:V(1=66%,0=33%) 1:V(3=94%,2=5%) 2:V(3=94%,2=5%) |
| 75 | 5 | 0:F(12=60%,0=20%) 1:V(2=60%,3=40%) 2:F(18=60%,0=40%) 3:V(0=100%) |
| 76 | 6 | 0:F(12=50%,1=33%) 1:V(2=66%,3=33%) 3:V(0=100%) 7:V(0=100%) |
| 77 | 250 | 0:V(0=97%,1=1%) 1:V(3=94%,0=6%) 2:V(3=99%,2=0%) |
| 78 | 249 | 0:V(0=97%,21=1%) 1:V(3=93%,0=6%) |
| 79 | 2 | 0:V(0=100%) 1:V(1=100%) 2:F(12=100%) 3:V(3=100%) 4:V(3=100%) 7:V(0=100%) |
| 80 | 52 | 0:V(2=100%) 1:V(1=100%) 2:V(0=100%) 3:F(12=100%) 4:V(2=100%) |
| 81 | 351 | 0:F(1=49%,10=47%) 1:V(3=100%) 2:V(3=100%) 3:F(21=54%,0=39%) |
| 82 | 146 | 0:V(3=100%) |
| 83 | 2 | 0:V(3=100%) 1:V(0=50%,1=50%) 2:V(0=100%) 3:V(0=100%) |
| 84 | 19 | 0:V(1=57%,0=42%) 1:V(2=100%) 2:F(0=84%,18=15%) 3:V(0=100%) |
| 85 | 12 | 0:V(3=100%) 1:V(3=100%) 2:V(0=100%) 3:V(0=100%) |
| 86 | 1 | 0:V(1=100%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 87 | 3 | 0:V(0=66%,3=33%) 1:V(0=66%,3=33%) 2:V(0=100%) 3:V(0=100%) 4:F(0=66%,18=33%) |
| 88 | 20 | 0:F(10=70%,1=30%) |
| 89 | 2 | 0:V(0=100%) 1:V(2=100%) 2:V(0=100%) 3:V(0=100%) 4:V(0=100%) |
| 90 | 7 | 0:V(2=100%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) |
| 91 | 420 | 0:V(2=80%,3=15%) 1:V(1=100%) 2:V(0=99%,12=0%) 3:V(0=85%,2=15%) 4:F(0=55%,16=44%) 6:F(0=55%,19=44%) 7:V(0=100%) |
| 92 | 1 | 0:V(1=100%) 1:V(3=100%) 2:V(0=100%) 3:V(0=100%) 4:V(0=100%) |
| 93 | 6 | 0:V(1=66%,0=33%) 6:F(0=50%,19=33%) 7:V(0=100%) |
| 94 | 3 | 0:F(12=66%,1=33%) 1:V(3=66%,2=33%) |
| 95 | 2 | 0:V(0=50%,1=50%) 1:V(2=100%) 2:V(2=100%) 3:V(0=100%) 6:F(18=100%) 7:V(0=100%) |
| 96 | 2 | 0:V(1=50%,2=50%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 97 | 11 | 0:V(2=100%) |
| 98 | 1 | 0:V(2=100%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 5:V(1=100%) 6:V(0=100%) 7:V(0=100%) |
| 99 | 148 | 0:F(1=65%,10=27%) 1:V(3=100%) 2:V(3=100%) |
| 100 | 3 | 0:V(3=100%) 6:F(18=66%,0=33%) 7:V(0=100%) |
| 101 | 4 | 0:V(3=75%,2=25%) 2:F(18=75%,0=25%) 3:V(0=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 102 | 29 | 0:V(3=100%) 1:V(3=96%,0=3%) 2:V(3=96%,0=3%) 3:V(0=100%) 4:V(3=100%) 5:V(3=100%) 6:V(3=100%) 7:V(0=100%) |
| 103 | 21 | 0:V(3=100%) 1:V(3=100%) 2:V(3=100%) 3:V(3=100%) |
| 104 | 22 | 0:V(3=100%) 1:F(1=36%,10=36%) 2:F(0=63%,18=31%) 3:V(0=95%,4=4%) |
| 105 | 15 | 0:V(2=100%) |
| 106 | 34 | 0:V(3=100%) 1:V(3=100%) |
| 107 | 6 | 0:F(1=50%,0=33%) 1:V(2=83%,3=16%) 2:V(2=100%) 3:V(0=100%) 6:F(18=66%,0=33%) 7:V(0=100%) |
| 108 | 19 | 0:F(0=47%,1=21%) 1:V(2=100%) 2:V(2=100%) |
| 109 | 7 | 0:F(10=57%,0=28%) 1:V(0=85%,1=14%) 2:V(0=100%) 3:V(0=100%) |
| 110 | 6 | 0:V(3=100%) |
| 111 | 1 | 0:F(12=100%) 1:V(2=100%) 6:F(19=100%) 7:V(0=100%) |
| 112 | 32 | 0:V(0=100%) 1:V(3=100%) 6:F(0=43%,19=37%) 7:V(0=100%) |
| 113 | 13 | 0:V(3=100%) 1:V(0=69%,1=30%) 3:V(0=100%) |
| 114 | 13 | 0:V(3=100%) 1:V(0=100%) 2:F(18=84%,0=15%) 3:V(0=100%) |
| 115 | 1 | 0:F(10=100%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 6:F(18=100%) 7:V(0=100%) |
| 117 | 12 | 0:F(21=91%,0=8%) 1:V(0=66%,1=33%) 2:F(0=91%,20=8%) 3:V(0=100%) |
| 118 | 4 | 0:F(10=100%) 1:V(3=100%) 2:V(1=100%) 3:V(0=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |
| 119 | 2 | 0:F(21=100%) 1:V(3=100%) 2:V(0=100%) 3:V(0=100%) 6:F(0=50%,18=50%) 7:V(0=100%) |
| 120 | 132 | 0:V(3=99%,0=0%) 1:F(0=56%,1=21%) |
| 123 | 8 | 0:V(3=100%) 2:F(0=87%,18=12%) 3:V(0=100%) |
| 125 | 5 | 0:V(3=100%) 1:V(1=100%) 7:V(0=80%,3=20%) |
| 126 | 32 | 0:V(3=100%) 1:F(0=59%,10=34%) 2:F(18=56%,0=43%) 3:V(0=100%) |
| 127 | 41 | 0:F(12=85%,1=12%) 2:F(18=87%,0=12%) 3:V(0=100%) |
| 128 | 1 | 0:F(12=100%) 1:V(2=100%) 2:V(0=100%) 3:V(0=100%) 6:F(18=100%) 7:V(0=100%) |
| 130 | 4 | 0:V(3=100%) 1:F(1=75%,10=25%) 3:V(0=100%) 6:F(0=75%,18=25%) 7:V(0=100%) |
| 131 | 61 | 0:V(3=98%,2=1%) 1:V(0=91%,3=6%) 2:V(0=98%,18=1%) 3:V(0=100%) |
| 132 | 6 | 2:F(0=83%,18=16%) 3:V(0=100%) 6:F(18=83%,0=16%) 7:V(0=100%) |
| 133 | 2 | 0:V(1=100%) 1:V(3=100%) 2:V(0=100%) 3:V(0=100%) 6:F(18=100%) 7:V(0=100%) |
| 134 | 4 | 0:F(1=50%,10=50%) 1:V(3=100%) 2:V(0=100%) 3:V(0=100%) |
| 135 | 1 | 0:V(3=100%) 1:V(0=100%) 2:V(0=100%) 3:V(0=100%) 6:F(18=100%) 7:V(0=100%) |
| 136 | 7 | 0:V(3=100%) 1:F(10=42%,1=28%) 2:F(0=85%,18=14%) 3:V(0=100%) 6:F(0=71%,18=28%) 7:V(0=100%) |
| 137 | 14 | 0:V(3=100%) 1:F(1=57%,21=35%) 2:V(2=42%,3=42%) 3:V(0=100%) 6:V(0=100%) 7:V(0=92%,4=7%) |
| 138 | 14 | 0:F(0=85%,10=7%) 1:V(2=100%) 2:V(3=100%) 3:V(0=100%) 5:V(0=78%,1=14%) 7:V(0=92%,4=7%) |
| 139 | 2 | 0:F(0=50%,21=50%) 1:V(3=100%) 3:V(0=50%,1=50%) 4:V(0=50%,1=50%) 5:V(0=50%,1=50%) 6:V(0=100%) 7:V(0=100%) |
| 140 | 1 | 0:V(0=100%) 1:V(3=100%) 2:V(3=100%) 3:V(3=100%) 6:F(18=100%) 7:V(0=100%) |
| 141 | 1 | 0:V(0=100%) 1:V(3=100%) 2:V(3=100%) 3:V(3=100%) 4:V(0=100%) 5:V(0=100%) 6:V(0=100%) 7:V(0=100%) |

### 14.3 Spike status after the census

- **S1a** narrowed & confirmed against real data (B-065a / check 10, 2026-11-10): candidate per-opcode slot table
  `arc_vm_candidate_signature()` matches the real on-disk census with 100% agreement (50 SCT + 135 SAT opcodes,
  1480/1480 slot cells, 0 differences); slot meanings and the V/F choice for tags ≤ 6 still need observation (S1d). Open.
- **S1b** resolved negatively for the strict reading: the entry array is variable-length (0..221) and not a
  fixed 36-slot attachment table; how attachment points select entries stays open (needs check 7).
- **S1c** narrowed (checks 7/8 partial, §14.1, B-089/D-092): on-disk attachment `counters` are all zero in the
  decoded sample, `flags` carry data; packing + flag meaning still need Proton observation. Open.
- **S1d** open (Proton observation). No UAP-added opcode in this install (check 4).
- **S1e** resolved for loader mapping (B-065d, 2026-11-10): VFS load-by-number successfully indexes and loads
  all 2421 `.scr` and 709 `.dlg` files on the real install via `arc_scrvfs_fetch_*`, caching them in `arc_cache`
  with zero evictions and 100% second-pass hit rate; 0/108 attached `script_id`s miss a `.scr`. SAP indexing
  remains open until Proton observation.
- **S1f** → SA-07 / B-069 (DLG aggregates in `fmt-dlg.md` §16.1).

## 15. Spikes (unknowns + how to resolve) — all under B-062
| ID | Unknown | Method |
|---|---|---|
| S1a | **Per-opcode operand signatures** (which of the 8 slots are SVT values vs SFO objects, and each slot's meaning) — §4, the central gap | §14 check 5 census on the Mac data + observe representative scripts under Proton; corroborate with Eventscripts.rtf/editor docs (facts only); build the signature table before the VM interprets operands |
| S1b | **Entry indexing**: is the entry array strictly indexed by attachment point (ArcNET) for every file, and how does the terra-arcanum "5-byte attachment bitmask" relate? | §14 check 3 (num_entries distribution) + decode a known object's attachment vs its `.scr` under Proton; confirm entry[P] runs on point P |
| S1c | **Local state model**: counter packing in `GameObjectScript.counters`, local-flag vs local-var vs counter distinction, index spaces for global/PC vars & flags | §14 checks 5/8 + observe a flag-setting script (e.g. a once-only trap) across a save/reload |
| S1d | **Opcode effects** (the §5 plain-words effects are inferred from names) + any UAP-added opcodes | Observe representative scripts under Proton (black-box, D-022); verify effect per opcode; enumerate UAP extras (§10) |
| S1e | **`.scr` naming / number→file mapping** and whether a `.scr` can be loose vs archived | SA-01 VFS + §14 check 7; observe the load path under Proton |
| S1f | **DLG DSL grammar** and its mapping onto §5 primitives | **SA-07** (`fmt-dlg.md`); §9 only pins the link here |

> **Note for the impl team.** Build the reader now from §2–§3 (byte layout is firm: 64-B prefix + 132-B
> entries, 44-B actions, offsets in §3) exactly like the other `src/fmt` readers (D-044): buffer-based,
> integer-only, bounds-checked, **error codes not aborts**, and **stop on an unknown opcode** rather than
> guess (§5). Keep operands as raw `(op_type u8, op_value i32)` pairs — do **not** hard-code per-opcode
> operand meanings until B-062's signature table (S1a) lands; the raw-pair reader is correct for round-trips
> under either interpretation, mirroring how the ART reader uses file-order indices (A6) and the PRO reader
> uses a wire-type resolver callback (P1).
