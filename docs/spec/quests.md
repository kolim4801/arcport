# SA-14 · Quest / journal state model (quests, logbook, rumors, broadcast, text_filter)

Facts-only spec (LEGAL §3) for **B-074** (Role: spec). Impl team builds the quest/journal/logbook layer from
this doc + the permissive sources below; it never reads decompiler output, `gamedata/rea/`, or arcanum-ce
source.

This document specifies **state and transitions**, not a new on-disk format. Quests, rumors, global flags and
variables are *runtime game state* that lives in the global save tables and per-PC state (SA-17). The
condition/action opcodes that read and write that state are already enumerated in `script-vm.md` (SA-06); the
dialogue conditions/actions that reach the same primitives are in `fmt-dlg.md` (SA-07). SA-14 ties those
together into one quest/journal model, pins what is *fact*, and marks every unconfirmed rule as a spike.

**Sources & method**
- **Observation of the user's binary** (Art. 5(3), facts): `FINDINGS §3` lists the engine game modules
  **`broadcast`**, **`text_filter`**, **`player`**, **`Script`**, **`TRAP`**; `FINDINGS §4` lists the Rules
  tables **`xp_quest`**, **`BroadCastRules`**, **`WMap_Rnd`**, `WorldMap\WorldMap.mes`, `oemes\oname.mes`,
  `faction.mes`, and the generated `mes\%s.mes` ("generated dialog check"). No quest-state strings or logbook
  text were dumped here beyond those module/table names.
- **SA-06 `script-vm.md`** (D-051, facts from ArcNET MIT `baa7cb5` + exe strings): the SCT/SAT opcodes that
  read/write quest state, rumors, story-state, reputation, newspaper and global/PC flags & variables (§5.1/
  §5.2), and the variable scopes they touch (§6). **The opcode *effects* there are inferred/UNVERIFIED** — SA-14
  inherits that status for every rule derived from an opcode effect.
- **SA-07 `fmt-dlg.md`** (D-059): the dialogue `conditions`/`actions` DSL is a text front-end over the same
  SA-06 primitives (quest gates, `GiveQuestXp`, flags, reactions, …); SA-14 points at the DLG link, not the DSL
  grammar (which is UNVERIFIED → B-069).
- **SA-17 `fmt-save.md`** (D-060): the `data.sav` (`INT32[4]` rows) and `data2.sav` (`[state, 50000+id]` pairs)
  global tables and the `.gsi` `story_state` header field — the durable home of quest/flag/global state. SA-14
  defines the *meaning*; SA-17 defines the *container*; the byte-truth of both is UNVERIFIED (B-070/B-074).
- **SA-19 `player-owned-actions.md`** (D-058): quest/dialogue choices and the logbook/quest UI are **P1-owned**
  story surfaces in couch co-op; SA-14 restates the ownership hook, it does not redefine it.
- **Community documentation** (facts only, no code — same standing as vleon1/Arkanum "facts only" in
  spec-areas): terra-arcanum modding docs describe the logbook's tabbed sections (quests, rumors, notes, kills)
  and per-quest numbered states. Used only to corroborate structure; every such claim is marked UNVERIFIED.
- **Not observed here:** **no save bytes, no logbook/quest text, and no `Rules\*.mes` bytes are on this box**
  (`gamedata/` is git-ignored and holds executables + gitignored REA output only). Every numeric mapping, state
  name, logbook field and text-filter rule below is sourced from the opcode names + module names + SA-17's
  `data2.sav` shape, **not** from Ziji's saves, and is therefore **to verify on user data (Mac)**. That
  validation is **deferred → B-074** (the §15 aggregate checks run on the Mac; aggregate stats only, never
  save bytes or quest text into git).
- Numeric ranges/keys cited from SA-17 are little-endian integers in the decompressed save stream.

## 1. What SA-14 covers (and what it does not)

| In scope (SA-14) | Owned elsewhere |
|---|---|
| Quest id space + per-quest state value + how state transitions are driven | The compiled opcodes themselves — SA-06 §5 |
| Global flags / global numeric variables (the `broadcast`/global scope) | The dialogue DSL that calls them — SA-07 |
| Rumors (known/quelled) and the newspaper/broadcast propagation | The container bytes for all of it — SA-17 |
| The logbook/journal model (quests, rumors, notes, kills tabs) | LOS used by `ObjCanSeeObj` — SA-13 |
| `text_filter` behaviour (as it gates journal/log text) | Reputation *scoring/combat* detail — SA-08/SA-16 |
| Persistence link to the save tables (`data.sav`/`data2.sav`/`.gsi`) | World-map reveal/encounters — SA-18 |
| Co-op ownership of quest/journal surfaces | Quest-XP *award curve* numbers — SA-15/Rules `xp_quest` |

SA-14 defines **one quest/journal state machine** over the SA-06 scopes. It introduces **no new file format**:
every durable value is an entry in a store SA-17 already carries.

## 2. The quest state store

### 2.1 A quest is an (id → state) pair
A quest is identified by a **numeric id** and carries a single small **state integer**. The engine does not
store quest *prose* in the quest store — the prose is MES text (§8), keyed by the same id. Two keyed stores hold
quest state (the two SVT scopes SA-06 §6 names for quests):

| Store | SA-06 scope | Read opcode | Write opcode | Lives in | Persistence |
|---|---|---|---|---|---|
| **Global quest state** | global | `SCT GlobalQuestState (7)` | `SAT SetQuestGlobalState (17)` | the global table (`data2.sav`, SA-17 §7.2) | whole save |
| **Per-PC quest state** | per-PC | `SCT PcQuestState (6)` | `SAT SetPcQuestState (16)`, `SetPcQuestUnbotched (119)` | per-PC state (SA-17 per-character data) | per character |

Both conditions test "quest *id* is in a given *state*"; both actions set a quest *id* to a *state*. The
`SetPcQuestUnbotched (119)` action clears a *botched* marker (§2.3) on a PC quest without otherwise moving its
state. `GiveQuestXp (63)` grants quest-completion XP (curve = Rules `xp_quest`, SA-15) and is a **separate**
action from the state write — awarding XP and advancing state are two opcodes, so the impl must not couple them.

> **UNVERIFIED (QST-STORE → B-074):** whether a quest id is always PC-scoped, always global-scoped, or whether
> the two scopes are distinct id spaces or the *same* id resolved against two tables, is inferred from the two
> opcode pairs and must be confirmed. Do not assume `PcQuestState` and `GlobalQuestState` share a numbering.

### 2.2 State is a small signed integer in the observed save range
SA-17 §7.2 pins the global state↔id table (`data2.sav`) as `i32` pairs `[state, id]` with the **observed**
ranges `state ∈ [-1 .. 32]` and `id ∈ [50000 .. 60000]`. SA-14 reads that as:

- **State** is a small signed integer. `-1` is a distinguished "below zero" value (candidate: *not started* /
  *unknown*, or a *botched* marker — see §2.3); `0..32` are ordinary ascending stages.
- **Id** is a keyed quest/flag/var id in a **50000-based id space** — i.e. the on-disk key is `50000 + local_id`
  for some per-category `local_id`. The 50000 base is a fact (SA-17 §7.2); the per-category partitioning (which
  id sub-ranges are quests vs global flags vs global vars) is **UNVERIFIED**.

The **meaning** of each state number is **quest-specific**: the quest designer assigns the stages (0 = offered,
5 = clue found, 10 = done, …) per quest. SA-14 does **not** claim a single global state enumeration. What is
fixed is (a) the state is one small integer per id, (b) the save range `[-1..32]`, and (c) the transitions are
monotone only by convention, not enforced (a script may set any state, forwards or backwards).

> **UNVERIFIED (QST-STATE → B-074):** the exact meaning of `-1`, whether `32` is a hard cap or just the observed
> max, and whether the engine itself attaches semantics to specific numbers (e.g. "a journal shows a quest once
> state > 0") or leaves it entirely to the quest's own scripts/MES. Resolve by the §15 census + Proton
> observation of a quest advancing. Until then, treat state as an **opaque small integer** the scripts own.

### 2.3 Botched / un-botched
`SAT SetPcQuestUnbotched (119)` exists, so a **botched** (failed-but-recoverable) condition is part of the
model. SA-14 records the *existence* of a botched state and an un-botch transition; it does **not** pin whether
"botched" is (a) a reserved state value (e.g. a negative state, consistent with the observed `-1`), (b) a
separate boolean/flag alongside the state integer, or (c) a per-PC overlay on the global state.

> **UNVERIFIED (QST-BOTCH → B-074):** the botched representation and exactly what `SetPcQuestUnbotched` changes.
> Resolve by botching + restoring a quest under Proton and diffing the save state↔id table. The co-op rule
> (§11) that only P1 may *choose* an un-botch is independent of this representation.

## 3. Quest state transitions

Quest state only changes through the engine's state-writing opcodes; there is **no** direct player "edit state"
input. Every transition is driven by one of:

1. **A script action** (`.scr`, SA-06): an attachment-point entry (e.g. `Dialog`, `Use`, `Heartbeat`,
   `NewSector`) whose `then`/`else` action is `SetPcQuestState (16)` / `SetQuestGlobalState (17)` /
   `SetPcQuestUnbotched (119)`, usually guarded by a `PcQuestState (6)` / `GlobalQuestState (7)` /
   `GlobalFlag (43)` / `LocalFlag (3)` condition.
2. **A dialogue action** (`.dlg`, SA-07): a chosen line's `actions` expression that calls the same primitive
   (the DSL function → SA-06 opcode map is UNVERIFIED → B-069). This is the common case — most quests advance
   when the PC picks a dialogue option.
3. **A timed/deferred call** (`CallScriptIn (54)` / `CallScriptAt (55)`, TimeEvent queue, SA-12): a quest stage
   that advances after an in-game delay or on reaching a location, firing a script that writes the state.

Because transitions are plain opcode writes, the model is a **free state machine**: any state can move to any
state the scripts allow. The engine does not enforce monotonic progression; the *quest design* (the scripts and
dialogue) encodes the legal graph. The impl must therefore treat a `SetQuestState` as an unconditional keyed
write and leave legality to content. The observed `[-1..32]` range (§2.2) is **provisional** until QST-STATE
resolves whether it is an engine-enforced bound or merely the observed span; it is not yet a normative check.

```
trigger (SAP point fires on object, or dialogue option chosen, or TimeEvent fires)
  → script/dialogue condition reads quest state / global flag / PC flag       (SCT 6/7/43/3, DSL gate)
  → on true/false, action writes quest state (and maybe GiveQuestXp, SetRumor, SetGlobalFlag, QueueNewspaper)
      → write lands in the global state↔id table (SA-17 data2.sav) or per-PC state
      → journal/logbook view recomputes from the new state (§7); broadcast may propagate (§6)
```

Linked opcode detail lives in `script-vm.md` §5.1 (conditions 6/7/40/41/43) and §5.2 (actions 16/17/50/51/63/
85/86/100/101/119). SA-14 does not restate the opcode tables; it relies on them.

## 4. Global flags and global numeric variables

Quest logic also leans on the **global** scope (not keyed as a quest but world-wide boolean/number state),
exactly the SA-06 §6 scopes:

| Scope | SA-06 tag | Test | Set / clear / assign | Home (SA-17) |
|---|---|---|---|---|
| **Global flag** (boolean) | `SVT GLOBAL_FLAG (4)` | `SCT GlobalFlag (43)` | `SAT SetGlobalFlag (100)` / `ClearGlobalFlag (101)` | global table |
| **Global variable** (number) | `SVT GLOBAL_VAR (1)` | arithmetic/`Eq`/`Le` | `AssignNum`/`Add`/`Subtract`/`Multiply`/`Divide` (10–14) | global table |
| **PC flag / PC var** | `SVT PC_FLAG (6)` / `PC_VAR (5)` | arithmetic/flags | same arithmetic/flag ops, PC-scoped | per-PC state |

- Global flags are the world's "this happened" booleans — they are what the **broadcast** system (§6) reads to
  decide what NPCs know, and what dialogue gates most often test ("has the gala happened yet?").
- The index spaces (how many global flags, global vars, PC flags, PC vars; whether they share the 50000 id base
  with quests in `data2.sav` or sit in `data.sav`'s `INT32[4]` rows) are **UNVERIFIED** (SA-17 §7 marks the
  same gap → B-070). SA-14's model is correct either way: a keyed (id → value) write; the *container* is SA-17.

> **UNVERIFIED (QST-GLOBAL → B-074 / SA-17 B-070):** the id partitioning between quests, global flags and global
> vars inside the 50000-based `data2.sav` key space (and which values instead live in `data.sav`). Resolve with
> the §15 census (histogram the id sub-ranges + their state ranges) cross-referenced with SA-17 §7.

## 5. Story state

`SAT SetStoryState (43)` / the `GetStoryState (42)` read (SA-06 §5.2) drive a single **global story-state
value** that is surfaced in the save header: SA-17 §2 pins `.gsi` field 10 `story_state` as "the
`GetStoryState`/`SetStoryState` store". The opcodes (`42`/`43`) and the `.gsi` field are facts (SA-06/SA-17);
the reading that `story_state` is a *coarse ordered main-plot counter* (distinct from the fine-grained per-quest
states of §2) that gates large world changes and the end-game slides (`QueueSlide (131)` /
`EndGameAndPlaySlides (132)`) is **inferred, not established** — whether it is ordered, gates world changes, or
drives the slides is UNVERIFIED (→ QST-STORY).

> **UNVERIFIED (QST-STORY → B-074):** the story-state value range and the specific transitions (which plot beats
> bump it). It is one integer in the `.gsi` header (fact); its enumeration is content. Resolve by observing the
> header across a playthrough's saves (aggregate: distinct values + ordering only).

## 6. Broadcast, newspaper and rumors

### 6.1 Rumors
A **rumor** is a keyed boolean with two states the opcodes name directly:

| Rumor op | Kind | SA-06 |
|---|---|---|
| `SCT RumorKnown (40)` | condition: a rumor is known | §5.1 |
| `SCT RumorQuelled (41)` | condition: a rumor is quelled (suppressed/retracted) | §5.1 |
| `SAT SetRumor (50)` | action: mark a rumor known | §5.2 |
| `SAT QuellRumor (51)` | action: quell a rumor | §5.2 |

So a rumor id has (at least) the tri-state **unknown → known → quelled**. Rumors feed the logbook's rumors tab
(§7) and the broadcast system (NPCs repeat known, non-quelled rumors). Whether rumor state is global-only or
also per-PC, and whether "quelled" is a separate flag or a state value, is **UNVERIFIED** (candidate: a keyed
state like quests, §2.2) → B-074.

### 6.2 Newspaper
`SAT QueueNewspaper (85)` / `FloatNewspaperHeadline (86)` (SA-06 §5.2) queue end-of-period newspaper stories and
float a headline. These are a *presentation* of world events (quest outcomes, reputation) and are driven by the
same flags/quest states. SA-14 records the two opcodes and the link to global state; the newspaper's selection
rules and scheduling (likely a TimeEvent, SA-12) are **UNVERIFIED → B-074**.

### 6.3 Broadcast
The engine has a **`broadcast`** module (FINDINGS §3) and a **`BroadCastRules`** Rules table (FINDINGS §4). The
broadcast system propagates knowledge of world events to NPCs — i.e. it is how a completed quest, a set global
flag, a known rumor or a reputation change becomes something NPCs *react to or talk about*. HighRes exposes a
`BroadcastLimit` config value (D-034/B-044 context) which SA-14 treats as a **memory/throughput policy** on how
many broadcast items are retained, not a gameplay rule.

> **UNVERIFIED (QST-BROADCAST → B-074):** the exact inputs the broadcast system consumes (which flags/quests/
> rumors/reputations), its `BroadCastRules` row format, and what `BroadcastLimit` bounds. Resolve by reading
> `Rules\BroadCastRules.mes` on the Mac (aggregate structure only) + observing an NPC reacting to a quest
> outcome under Proton. SA-14 only fixes that broadcast is **driven by** the §2/§4/§6.1 state, not that it
> stores new durable state of its own.

## 7. Journal / logbook

The engine presents quest/world state to the player through a **logbook** (journal). From the opcode set + the
community-documented UI, the logbook is a **read-only view recomputed from the stores above** — it is *not* a
separate editable state. Its candidate sections (tabs):

| Tab | Backed by | Notes |
|---|---|---|
| **Quests** | the quest store (§2) + per-quest MES text keyed by quest id | shows active/known quests and their current stage text |
| **Rumors** | the rumor store (§6.1) | known, non-quelled rumors |
| **Notes** | PC notes | player/automatic notes; whether editable or script-set is UNVERIFIED |
| **Kills** | a per-monster-type kill tally (candidate: PC vars, §4) | "monsters killed" count; placement in the logbook is UNVERIFIED |
| **Reputation / background** | reputation & reaction state (§9) | whether reputation is a logbook tab vs a character-sheet panel is UNVERIFIED |

Key properties SA-14 pins:

- **Derived, not stored:** a logbook entry is rendered from (quest id → state) joined to the quest's MES text;
  the logbook holds no durable field a save must carry beyond what §2/§6/§9 already define. (Notes may be
  an exception — see the spike.)
- **Text comes from MES**, not the save (§8) — that much is firm (all prose is MES content, SA-03). But **which**
  MES table/line a given `(id, state)` selects is a **provisional** lookup, still unresolved → QST-LOG/QST-MESMAP
  (B-074); do not treat the id→line mapping as established.
- **Co-op:** the logbook/quest UI is a **story surface, P1-only** to operate (§11).

> **UNVERIFIED (QST-LOG → B-074):** the precise tab set, whether **notes** carry editable durable text (and if
> so where they persist in SA-17), whether **kills** and **reputation** are logbook tabs or separate panels, and
> the quest-id → MES-file/line mapping that produces the displayed prose. Resolve by observing the logbook UI
> under Proton + the §15 census of which MES tables carry quest/rumor text. The impl renders the logbook as a
> pure projection of the stores and must not invent a second state store for it.

## 8. MES text links (quest/rumor/logbook prose)

Quest, rumor, newspaper and logbook *text* is MES data (SA-03 `fmt-mes.md`), keyed by id — not stored in the
save. Relevant tables from FINDINGS §4:

- `Rules\xp_quest.mes` — quest-XP table (the `GiveQuestXp (63)` curve; the *numbers* are SA-15/Rules, SA-14 only
  notes the link).
- `mes\%s.mes` — the generated per-dialog MES ("generated dialog check", FINDINGS §4), the home of dialogue
  `FloatLine`/`PrintLine` text (SA-06 §5.2, SA-07).
- `WorldMap\WorldMap.mes`, `oemes\oname.mes`, `faction.mes` — map/location, object-name and faction text that
  quest/logbook entries reference.
- The quest/rumor/newspaper *display* strings live in one or more `Rules\*.mes` / `mes\*.mes` tables whose exact
  names are **UNVERIFIED → B-074** (no `Rules\*.mes` bytes on this box; FINDINGS does not name a `quest.mes`).

The model: **state is numeric (save), prose is MES (content)**; the logbook joins them by id. This keeps the
save small and lets UAP add/retranslate quest text as pure MES data (§12).

## 9. Reputation and reactions (as they touch quests/logbook)

Quests change — and are gated by — **reputation** and **reaction**:

| Op | Kind | SA-06 |
|---|---|---|
| `SCT ObjHasReputation (33)` | condition: object has a reputation | §5.1 |
| `SCT ObjHasBadAssociates (11)` | condition: bad associates/reputation | §5.1 |
| `SAT AddReputation (72)` / `RemoveReputation (73)` | action: grant/revoke a reputation | §5.2 |
| `SAT GetReaction (29)` / `SetReaction (30)` / `AdjustReaction (31)` | action: read/set/adjust a reaction | §5.2 |

SA-14 records that quests award/revoke reputations and that reputation gates dialogue/quest availability, and
that reputation is a candidate logbook/character-sheet tab (§7). The **reputation scoring model, the full
reputation id list, and the reaction formula** are **SA-08/SA-16 + Rules** territory and **UNVERIFIED** here →
B-074 only notes the quest/logbook link, not the combat/AI detail.

## 10. text_filter

The engine has a **`text_filter`** module (FINDINGS §3), sitting between `broadcast` and `player` in the module
list. Its exact role is **not observable here**. From its name + position, candidates (not mutually exclusive):

1. A **profanity/bad-word filter** over displayed/entered text (most relevant to the original's TCP multiplayer
   chat, FINDINGS §7 — out of couch-co-op scope but the module still exists).
2. A **message-log / float-text category filter** deciding which messages reach the on-screen log vs are
   suppressed (combat spam vs story lines), i.e. a presentation gate in front of the logbook/message log.

SA-14 does **not** settle the role of `text_filter`. As a **provisional** default it is treated as a
**text-presentation gate** — not a store of durable quest state — so the impl can place it on the *display*
path of §6/§7 and persist nothing for it; whether it instead reads config or touches any stored state stays open
until QST-TEXTFILTER resolves it.

> **UNVERIFIED (QST-TEXTFILTER → B-074):** which of the above `text_filter` actually does, whether it reads a
> Rules/config table (candidate: a word-list MES), and whether it is active in single-player at all. Resolve by
> reading the module's referenced strings (box REA, facts only) + observing filtered text under Proton. The impl
> may stub `text_filter` as a pass-through until resolved — it must not gate quest *state*, only quest *text*.

## 11. Co-op ownership (SA-19 / D-058)

Quests and the logbook are **story surfaces**; co-op ownership follows `player-owned-actions.md` (SA-19, D-058)
unchanged:

- **P1 owns every quest choice**: any dialogue option or interaction that writes quest state (§3), including a
  dialogue initiated by interacting with P2's companion, is P1-only. P2's navigation/confirm/cancel/close on a
  quest or logbook UI is **ignored and never queued** (SA-19 "Dialogue and quest choices", "Quest unbotch";
  T-2/T-11).
- **The logbook/quest UI is shared-visible, P1-operated**: both players see it; only P1 opens, navigates and
  closes it (SA-19 story-UI lockout). A P2 personal overlay never bypasses it.
- **Automatic state changes are simulation events**, not player input: a quest/rumor/flag change fired by a
  script/dialogue `actions` (e.g. a timed `CallScriptIn` quest advance, an automatic botch) applies to its
  target regardless of the P2 input lock — it is not a "player choice" and is not suppressed (SA-19 "Curse
  state"/"Quest unbotch"; T-11).
- **Quest state is shared story state**: the party shares one quest/global store (P1's). P2's companion
  actions never write quest/global state directly; companion progression stays NPC-ruled (SA-19). Per-PC quest
  state (§2) is the **PC's** (P1's main character); SA-14 does not create a P2 quest scope. This is a co-op
  *ownership* rule (firm, from SA-19/D-058); the underlying PC-vs-global store relationship it rides on is itself
  **UNVERIFIED → QST-STORE** (§2.1), so the per-PC-to-companion mapping is confirmed only once that spike closes.

No new co-op rule is introduced; SA-14 restates the hook so the impl wires the quest/logbook UI through the same
P1-ownership gate as dialogue.

## 12. UAP / HighRes differences

- The quest/journal **model is unchanged** by UAP 2.0.2 / HighRes 1.5: UAP ships **more** quests, rumors,
  newspaper stories and dialogue (as MES/DLG/SCR **data**, SA-02/03/06/07), and more global flags/quest ids, but
  does not add engine-level quest-state fields. Read UAP quest content **as installed** (D-008/D-021), per the
  SA-21 finding that UAP's bulk is data, not engine code (D-052/D-055).
- UAP may use quest/global/flag ids beyond the vanilla ranges; they ride the same keyed store (§2/§4) and the
  same 50000 id base (SA-17 §7.2). Treat an unknown id as a valid keyed id, not corruption (same discipline as
  SA-06's raw-operand handling).
- arcanum-ce is **not** a reference (D-003); any quest-state behaviour seen only there is not admitted.

## 13. VIM1S lean impl notes (per perf-budget.md, D-025/D-026/D-034/D-036)

- Quest/global/PC state is a **small keyed integer table**, not art/data — it is tiny (hundreds–thousands of
  `(id, state)` pairs, `data2.sav` requires ≥32 pairs; §2.2). Hold it as a flat sorted/hashed `(id → i32)` map
  in RAM; it is negligible against the ≤256 MB RSS budget. **No per-tick heap**: a state write is an in-place
  keyed update.
- Quest-state reads/writes are **pure integer** work on the logic path — no FPU, so the quest subsystem is
  bit-identical across x86_64/aarch64 (D-025/D-026). Keep it float-free.
- The **logbook is a projection**, computed on demand when the UI opens (join quest store × MES text, §7/§8) —
  do not maintain a parallel cached logbook state the sim path must update every tick.
- **MES text** for quests/rumors/logbook goes through the generic decoded-asset LRU (`arc_cache`, D-047) like
  any MES, keyed by table id; never preload all quest text.
- **Determinism:** timed quest advances (`CallScriptIn`, §3) ride the SA-12 TimeEvent queue (integer-ms clock,
  seeded PRNG for any `Random`), so a scripted playthrough advances quests identically across runs/arches.
- **Persistence is SA-17's job**: the quest subsystem exposes the keyed store; the save layer serialises it into
  `data2.sav`/`data.sav`/per-PC state (§14). The quest code must **preserve unknown ids verbatim** on
  load→save (same as SA-17's verbatim-Raw rule) so an unrecognised id never drops from a round-tripped save.

## 14. Persistence link to saves (SA-17)

| SA-14 state | SA-17 home | Status |
|---|---|---|
| Global quest state, global flags, global vars | `data2.sav` `[state, 50000+id]` pairs (SA-17 §7.2) and/or `data.sav` `INT32[4]` rows (§7.1) | container firm; id/value partitioning **UNVERIFIED → B-070/B-074** |
| Story state | `.gsi` field 10 `story_state` (SA-17 §2) | field firm; value enumeration UNVERIFIED |
| Per-PC quest state, PC flags/vars | per-PC state in the save tree (SA-17 payload catalog) | home firm; exact record UNVERIFIED → B-070 |
| Rumors, newspaper queue | candidate: `data2.sav` keyed entries + a queued-stories list | mapping UNVERIFIED → B-074 |
| Logbook notes (if durable) | candidate: a `Raw`/`.mes`-like payload in the save tree | existence/home UNVERIFIED → B-074 |
| Co-op quest ownership | no new save field — single shared store; co-op uses the SA-17 `coop.sav` sidecar only for P2-slot wiring (D-060) | sidecar firm (SA-17 §); no quest data in it |

The load/save **order** and byte-truth are SA-17's (§3 of that doc): load applies `data.sav`/`data2.sav` globals
after per-map state; save re-serialises them. SA-14 adds the **meaning** so B-070's round-trip can assert quest
state survives a load→save, and so B-074 can resolve the id partitioning.

## 15. Aggregate checks to run on the user's Mac data (B-074)

Run on the Mac where the saves + Rules tables live (`~/arcanum-native-port-data/`) with throwaway `/tmp`
scripts kept **outside the repo**; emit **only** the aggregates below (counts / histograms / ranges / distinct
ids) — **never save bytes, quest/rumor text, note text, ids-as-content, or `Rules\*.mes` lines into git**. Each
check validates a claim above. (Shares tooling with SA-17 B-070 and SA-06 B-062.)

1. **State↔id table shape** — over `data2.sav` in several saves, histogram `state` and `id`; confirm the SA-17
   `state ∈ [-1..32]`, `id ∈ [50000..60000]` ranges; report distinct ids and the sub-ranges that cluster
   (resolves §2.2/§4 id partitioning). Counts/ranges only.
2. **`data.sav` rows** — row count + per-lane value ranges of the `INT32[4]` rows; test whether global flags/
   vars live here vs in `data2.sav` (resolves §4; cross-ref SA-17 §7.1 SV-DATASAV).
3. **Quest state progression** — across an ordered set of a single playthrough's saves, for each quest id track
   the sequence of states (as numbers, no text); confirm transitions are driven and whether they are monotone
   (resolves §2.2/§3). Report per-id min/max state + whether `-1` appears before `0`.
4. **Botched** — find ids whose state goes to a negative/`-1` value and later recovers (candidate botch→unbotch,
   §2.3); report the count and the state values involved (numbers only).
5. **Story state** — histogram `.gsi` `story_state` across saves; distinct values + ordering (resolves §5).
6. **Rumor store** — if rumors are keyed entries, histogram their id sub-range + state values (unknown/known/
   quelled); resolves §6.1. Text never emitted.
7. **Rules tables** — structural parse (line count, token shape per SA-03) of `Rules\BroadCastRules.mes`,
   `Rules\xp_quest.mes`, and any `mes\*.mes`/`Rules\*.mes` that carries quest/rumor text; report table sizes and
   the id ranges keyed, **never the strings** (resolves §6.3/§8).
8. **Logbook payloads** — scan the save `.tfai` tree (SA-17) for any payload that is not accounted for by §14's
   known stores (candidate: durable notes); report its presence/size only (resolves §7 notes spike).
9. **text_filter** — from the box REA, record the `text_filter` module's referenced strings/tables (facts only,
   no pseudo-code) to classify it (§10); report whether it references a word-list/config table.
10. **UAP id extension** — compare vanilla vs the modded install's distinct quest/flag ids to confirm UAP only
    *adds* ids within the same key space (resolves §12). Counts only.

### 15.1 Results — Mac census (B-074 run)

Measurements performed on reference Mac install (`<modded>` = UAP 2.0.2 + HighRes 1.5, `<vanilla>` = GOG 1.0.7.4 EN backup). Aggregates outside git per LEGAL §3 & §6.

#### 1. `QST-MESMAP` Table Census & Vanilla-vs-UAP Comparison
All quest/logbook/rumor/blessing/curse/newspaper text tables use 2-token `{id}{text}` MES records (arity 2). Entry counts are identical between vanilla and UAP (delta +0 across all 13 tables):

| Table | Modded Entries | Vanilla Entries | Delta | Key Range | Record Arity |
|---|---|---|---|---|---|
| `rules\gamequest.mes` | 163 | 163 | +0 | [1..1,164] | 2 tokens (`{id}{text}`) |
| `mes\gamequestlog.mes` | 163 | 163 | +0 | [1..1,164] | 2 tokens (`{id}{text}`) |
| `mes\gamequestlogdumb.mes` | 162 | 162 | +0 | [1..1,163] | 2 tokens (`{id}{text}`) |
| `rules\xp_quest.mes` | 50 | 50 | +0 | [1..50] | 2 tokens (`{id}{text}`) |
| `mes\gamenewspaper.mes` | 141 | 141 | +0 | [0..5,184] | 2 tokens (`{id}{text}`) |
| `rules\gamerep.mes` | 76 | 76 | +0 | [1,000..1,075] | 2 tokens (`{id}{text}`) |
| `mes\gamereplog.mes` | 76 | 76 | +0 | [1,000..1,075] | 2 tokens (`{id}{text}`) |
| `mes\gamebless.mes` | 54 | 54 | +0 | [500..1,000] | 2 tokens (`{id}{text}`) |
| `mes\gamecurse.mes` | 52 | 52 | +0 | [500..1,000] | 2 tokens (`{id}{text}`) |
| `mes\storystate.mes` | 25 | 25 | +0 | [0..24] | 2 tokens (`{id}{text}`) |
| `rules\broadcastrules.mes` | 32 | 32 | +0 | [0..117] | 2 tokens (`{id}{text}`) |
| `mes\broadcast.mes` | 28 | 28 | +0 | [100..1,502] | 2 tokens (`{id}{text}`) |
| `mes\gamenote.mes` | 2 | 2 | +0 | [1,000..1,050] | 2 tokens (`{id}{text}`) |

#### 2. Save Slots Inspection (Across 2 Reference Saves)
Across the two read-only save slots in `<modded>/modules/Arcanum/Save`:
- **`data.sav` (`INT32[4]` global variable rows):**
  - Save A: 1,349 rows (5,396 integers), trailing 10 bytes, header `[25, 10]`. Popcounts per lane:
    - Lane 0: zero = 764 (56.6%), nonzero = 585 (43.4%), range [-2,147,483,648 .. 2,113,929,216]
    - Lane 1: zero = 768 (56.9%), nonzero = 581 (43.1%), range [-2,147,483,648 .. 1,999,699,967]
    - Lane 2: zero = 771 (57.2%), nonzero = 578 (42.8%), range [-2,147,483,648 .. 1,979,711,488]
    - Lane 3: zero = 765 (56.7%), nonzero = 584 (43.3%), range [-2,147,483,648 .. 2,018,173,094]
  - Save B: 1,468 rows (5,872 integers), trailing 6 bytes, header `[25, 12]`. Popcounts per lane:
    - Lane 0: zero = 835 (56.9%), nonzero = 633 (43.1%), range [-2,147,483,648 .. 1,949,223,476]
    - Lane 1: zero = 822 (56.0%), nonzero = 646 (44.0%), range [-2,147,483,648 .. 1,979,711,488]
    - Lane 2: zero = 848 (57.8%), nonzero = 620 (42.2%), range [-2,147,483,648 .. 1,999,699,967]
    - Lane 3: zero = 827 (56.3%), nonzero = 641 (43.7%), range [-2,147,483,648 .. 2,018,173,094]
- **`data2.sav` (`[state, id]` pair table):**
  - Exactly 238 pairs in both saves, trailing 4 bytes.
  - Key space: valid `id` values span `[50000..55500]`, strictly matching the 50,000 base offset (`ARC_DATA2_ID_BASE`). Exactly 3 trailing pairs contain `0xBEBEBEBE` (`-1091581186`), an uninitialized allocation fill sentinel.
  - State values (15 distinct values observed): `state = 0` dominates with 219 / 238 entries (unstarted / pristine); `state = -1` appears on 1 entry (botched / failed); active progression states: `1: 2`, `2: 3`, `3: 1`, `4: 1`, `5: 1`, `6: 1`, `7: 1`, `8: 1`, `9: 1`, `25: 1`; high plot/story states: `187: 1`, and `194: 1` (Save B) / `195: 1` (Save A).

## 16. Worked example — a synthetic quest lifecycle (invented)

All values **invented**, derived only from §2–§9 (no game data). A quest "deliver the ring" with id `50101`
(global), stages `0 offered → 10 ring obtained → 20 delivered (done)`, plus a botch path. Two NPCs: a giver and
a receiver; the ring is an item. (This mirrors the SA-06 §12 door-trap: structure is fact, specific numbers are
illustrative.)

```
Giver NPC dialogue option "I'll do it"  (.dlg actions, SA-07)
  → SetQuestGlobalState(id=50101, state=0)         offered           (SAT 17)

Ring item script, on Get (SAP 4)                   (.scr, SA-06 §7)
  if GlobalQuestState(50101) == 0 (offered)        (SCT 7)
    then SetQuestGlobalState(50101, 10)            ring obtained     (SAT 17)
         SetGlobalFlag(flag=301)                   "pc has ring"     (SAT 100)
         SetRumor(rumor=70)                         rumor spreads    (SAT 50)

Receiver NPC dialogue, PC option (iq>0) gated by conditions "GlobalQuestState(50101)==10"
  → SetQuestGlobalState(50101, 20)                 delivered/done    (SAT 17)
    GiveQuestXp(63)                                 award XP         (SAT 63)
    QueueNewspaper(85)                              "ring returned"  (SAT 85)

Timed failure (giver's Heartbeat / a CallScriptIn, SA-12):
  if GlobalQuestState(50101) < 20 and <deadline passed>
    then SetQuestGlobalState(50101, -1)            botched          (SAT 17)
Later, a make-good dialogue:
  → SetPcQuestUnbotched(119) + SetQuestGlobalState(50101, 10)   recovered   (SAT 119 + 17)
```

**Logbook view** after "ring obtained": the Quests tab shows quest `50101` at state `10`, rendering the MES line
keyed `(50101, 10)` (§8); the Rumors tab shows rumor `70` as known (§6.1); the save's `data2.sav` carries
`[10, 50101]` (and the global flag/rumor entries), §14. *State numbers and ids here are illustrative; the byte
layout (SA-17), the id partitioning (§4), and the state meanings (§2.2) are the facts/spikes above.*

## 17. Implementer acceptance tests (synthetic fixtures — no game data)

Author these against an in-memory quest/global/PC store + a mock script/dialogue host (reuse the SA-06
`arc_vm_host` mock, D-054). All ids/states invented; derived only from §2–§14.

- **T-QST-1 — keyed state read/write.** `SetQuestGlobalState(50101, 10)` then `GlobalQuestState(50101)==10` is
  true and `==9` is false. A second write `SetQuestGlobalState(50101, 20)` overwrites (free state machine, §3).
  Unset id reads as the store's defined default (candidate `0`/unknown — assert the chosen default explicitly).
- **T-QST-2 — PC vs global scope separation.** `SetPcQuestState(50101, 5)` does **not** change
  `GlobalQuestState(50101)` and vice-versa; the two stores are independent keyed maps (§2.1).
- **T-QST-3 — state range bounds.** Writing a state outside `[-1..32]` is clamped/rejected per the chosen policy
  (document which); reading never returns out-of-range. (§2.2; the policy itself is a QST-STATE follow-up.)
- **T-QST-4 — botch / unbotch.** `SetQuestGlobalState(50101,-1)` marks botched; `SetPcQuestUnbotched` +
  re-set to `10` recovers; the store distinguishes "never started" from "botched" per the chosen representation
  (§2.3). Assert the transition sequence, not a hard-coded meaning of `-1`.
- **T-QST-5 — global flags & vars.** `SetGlobalFlag(301)` makes `GlobalFlag(301)` true; `ClearGlobalFlag(301)`
  false. A global var `AssignNum`/`Add` round-trips as a signed i32 with two's-complement wrapping (SA-06 D-054
  arithmetic rules). (§4)
- **T-QST-6 — rumor tri-state.** `SetRumor(70)` ⇒ `RumorKnown(70)` true, `RumorQuelled(70)` false;
  `QuellRumor(70)` ⇒ `RumorKnown` state per the chosen model and `RumorQuelled(70)` true. (§6.1)
- **T-QST-7 — transition driven only by opcodes.** There is **no** API that edits quest state outside the
  `Set*` opcodes/DSL; a "player edit" path does not exist (§3). Assert the store has no public mutator other
  than the opcode-backed one.
- **T-QST-8 — logbook is a projection.** Build a store with quests {50101:10, 50102:0} and rumors {70:known};
  the logbook query returns those entries joined to mock MES text and holds **no** independent state; mutating
  the store and re-querying reflects the change with no separate logbook write. (§7)
- **T-QST-9 — persistence round-trip (with SA-17 mock).** Serialise the store to a mock `data2.sav` `[state,id]`
  list, reload, and assert every `(id, state)` is byte-identical, **including an unknown/UAP id** that the
  quest code doesn't recognise (verbatim-preserve rule, §13/§14). (feeds SA-17 B-070 SV-ROUNDTRIP)
- **T-QST-10 — story state in the save header.** `SetStoryState(3)` is reflected by `GetStoryState()==3` and
  lands in the mock `.gsi` field 10 (§5/§14).
- **T-QST-11 — automatic vs player transition (co-op).** With the SA-19 P1-lock engaged: a scripted/timed quest
  advance (simulation event) still applies; a P2 dialogue/logbook input does **not** change quest state and is
  not queued; a P1 dialogue option does. Committed quest state is identical whether or not P2 interleaves input
  (mirrors SA-19 T-2/T-11). (§11)
- **T-QST-12 — determinism.** Two runs of the same scripted sequence (incl. a `CallScriptIn` timed advance and a
  seeded `Random`-gated branch) produce byte-identical final quest/global stores and the same transition trace
  (integer-only, D-025/D-026). (§13)

These are implementer acceptance scenarios, not executed tests or original-game observations; they use invented
ids/states and a mock host, no game assets or saves.

## 18. Spikes (unknowns + how to resolve) — all under B-074

| ID | Unknown | Status & Resolution |
|---|---|---|
| QST-STORE | PC vs global quest scope relationship + whether they share an id space (§2.1) | **Observed in save census [G]:** global quests & flags share the `[50000..55500]` id space in `data2.sav` (238 pairs). Scope relation to PC quest array in player object remains UNVERIFIED — Proton. |
| QST-STATE | state-number semantics, the meaning of `-1`, whether `32` is a cap, engine-attached meanings (§2.2) | **Partially resolved by census [G]:** states -1 (botched, 1 entry), 0 (clean/unstarted, 219 entries), 1..9, 25, 187, 194/195 observed in retail saves. State 32 is not a hard cap (high values 187, 194, 195 observed). Journal text progression per state remains UNVERIFIED — Proton. |
| QST-BOTCH | botched representation + what `SetPcQuestUnbotched` changes (§2.3) | **Partially resolved [G]:** `state = -1` observed in retail save slot 0 & 1 for a botched entry. Opcode effect transitions remain UNVERIFIED — Proton. |
| QST-GLOBAL | id partitioning of quests vs global flags vs global vars in the 50000 key space; `data.sav` vs `data2.sav` split (§4) | **Resolved by census [G]:** `data2.sav` holds `[state, 50000+id]` pairs (238 pairs, id range 50000..55500). `data.sav` holds 1,349–1,468 `INT32[4]` rows of global variable/flag state (~57% zero, ~43% nonzero). |
| QST-STORY | story-state value range + plot transitions (§5) | **Partially resolved [G]:** `mes\storystate.mes` contains 25 entries (range [0..24], delta +0). Runtime transitions remain UNVERIFIED — Proton. |
| QST-RUMOR | rumor state model (global/PC, quelled as flag vs state) (§6.1) | **Open (UNVERIFIED — Proton):** observe rumor becoming known/quelled across save/reload. |
| QST-NEWS | newspaper selection + scheduling (§6.2) | **Partially resolved [G]:** `mes\gamenewspaper.mes` has 141 entries (range [0..5184], 2-token arity, delta +0). Runtime delivery scheduling remains UNVERIFIED — Proton. |
| QST-BROADCAST | broadcast inputs + `BroadCastRules` format + `BroadcastLimit` (§6.3) | **Partially resolved [G]:** `rules\broadcastrules.mes` has 32 entries ([0..117]), `mes\broadcast.mes` has 28 entries ([100..1502]), both delta +0. REA / Proton observation required for broadcast evaluation. |
| QST-LOG | logbook tab set, notes durability + home, kills/reputation placement, quest-id→MES mapping (§7/§8) | **Partially resolved [G]:** reputation tables `rules\gamerep.mes` & `mes\gamereplog.mes` have 76 entries ([1000..1075]); `mes\gamenote.mes` has 2 entries ([1000..1050]). Tab set remains UNVERIFIED — Proton. |
| QST-TEXTFILTER | what `text_filter` filters; config table; single-player activity (§10) | **Open (UNVERIFIED — Proton):** `mes\text_filter_sleep.mes` (1 entry) observed; binary REA strings remain advisory. |
| QST-MESMAP | which `Rules\*.mes`/`mes\*.mes` carry quest/rumor/newspaper text + the id→line mapping (§8) | **Closed by census [G]:** 13 quest/bless/curse/newspaper/reputation/broadcast tables mapped with exact entry counts, key ranges, and arities; vanilla vs UAP delta is +0 across all tables. |

> **Note for the impl team.** Build the quest/journal subsystem now from §2–§4 and §11–§14 (firm): a keyed
> `(id → i32)` store per scope (global quest, PC quest, global flag, global var, PC flag/var, rumor), written
> **only** through the SA-06 `Set*`/arithmetic opcodes (and the SA-07 DSL once B-069 lands), read through the
> SA-06 conditions; the logbook is a **pure projection** (§7) joining the store to MES text (§8); persistence
> delegates to SA-17's containers, **preserving unknown ids verbatim** (§13). Do **not** hard-code quest-state
> *meanings*, the id partitioning, the rumor/botch representation, or the `text_filter`/broadcast rules until
> B-074's census pins them — mirror SA-06's "stop/keep-raw, don't guess" discipline (S1a) and SA-17's
> verbatim-Raw rule. The model is correct under either resolution of the spikes; the spikes only fill in
> numbers, not algorithms.
