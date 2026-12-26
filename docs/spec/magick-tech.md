# SA-09 · MagicTech: spells, tech schematics, aptitude, fatigue & effects

Facts-only spec (LEGAL §3) for the M5 MagicTech milestone. The impl team builds the MagicTech subsystem from
this doc + the already-landed readers (SA-03 MES, SA-04 PRO, SA-06 script VM); it never reads decompiler
output, `gamedata/rea/`, or arcanum-ce source.

MagicTech is a **behaviour + Rules-table subsystem**, not a new on-disk file format: its *data* rides in
`Rules\*.mes` tables (SA-03 MES container) and in object property fields (SA-04 PRO / SA-05 object codec),
and its *behaviour* is driven by the SA-06 opcodes. This doc pins where each piece lives, the **field layout**
of the MagicTech Rules tables (no game text), the aptitude / fatigue / duration / resistance model in words,
the maintained-spell and effect-application models, tech crafting, and the save/script/co-op links. Every
original-specific number or rule that cannot be observed on this box is marked **UNVERIFIED** against a named
observation (§9) and deferred to the byte-truth/observation spike **B-081**.

**Sources & method**
- **Observation of the user's binary** (Art. 5(3), facts): FINDINGS §3 lists a **`MagicTech`** engine module
  (alongside `Combat`, `Item`, `Party`, `Script`, `TRAP`); FINDINGS §4 lists the Rules tables
  `Rules\magictech.mes` and `Rules\spelllist.mes` (plus `*EyeCandy.mes`, `Lighting Schemes.mes`), and
  `fmt-mes.md` §6 records the exe string `Read line schematic.mes line %d: %d %d %d` (a `Rules\schematic.mes`
  of **three-integer tuples**). No spell/schematic **values or text** were dumped here — only the module name,
  the table filenames, and the schematic-tuple arity.
- **SA-06 opcodes** (`docs/spec/script-vm.md`, facts from ArcNET MIT enum names): the MagicTech verbs the
  script VM exposes — `CastSpell(48)`, `CastSpellOn(61)`, `CastFreeSpell(118)`, `CastUnresistableSpell(136)`,
  `ActionCastUnresistableSpell(121)`, `ActionCastFreeUnresistableSpell(122)`, `StopSpell(130)`,
  `GiveSpellMasteryInCollege(112)`, `GetMagictechAdjustment(80)`, `GetMagictechAdjustmentEx(91)`,
  `AddEffect(77)`, `RemoveEffect(78)`, `HealFatigue(76)`, `GetFatiguePoints(108)`,
  `PlaySpellEyeCandy(104)`, `StopSpellEyeCandy(116)`, `StartSchematicUi(129)`, `DrainCharges(135)`,
  `GrantOneFatePoint(117)`; and the conditions `KnowsSpell(48)`, `MasteredSpellCollege(49)`,
  `ObjHasBodySpell(14)`, `ObjIsInfluencedBySpell(35)`. Opcode **names** are facts; their **effects** are
  inferred and UNVERIFIED (SA-06 §5, B-062) — this doc reuses them only as the behaviour surface, it does not
  re-assert their effects as proven.
- **SA-03 / SA-04 / SA-05 / SA-11 cross-refs** (already specified): the MES line container (SA-03 §2, the
  lossless `(index, [sound], text)` triple + the `tig_str` "flag list / complex value" re-parse, SA-03 §6 —
  this doc **resolves SA-03 spike M5 for the MagicTech tables**); the object property body that stores a
  critter's known spells / tech degrees / active effects (SA-04 §3 / SA-05 instance body, the exact bits are
  SA-04 P1/B-067); the per-sector `aptitudeAdjustment` field (SA-05 §3.7); the schematic / character / spell
  UI surfaces (SA-11 §2 `schematic_ui_create`, the character sheet spells/tech page, the `Intgame`
  spell-maintain indicators).
- **Community documentation** (facts only, no code copied; same standing as vleon1/Arkanum in spec-areas
  "facts only"): terra-arcanum / fan references describe Magick as **colleges of spells** and Technology as
  **disciplines of schematics**, a signed **magick↔tech aptitude** axis, fatigue as the spell resource, and
  maintained spells that drain fatigue. These corroborate the *structure* and are used only to shape the model;
  every count/number taken from them is marked UNVERIFIED (§9).
- **Not observed here:** **no `Rules\*.mes`, `.pro`, or save bytes are on this box** (`gamedata/` is
  git-ignored and holds executables + gitignored REA output only). Every table-row layout, count, formula and
  numeric constant below is sourced from the observed filenames/opcodes + community docs, **not** from Ziji's
  data, and is therefore **unverified — byte-truth spike** until checked on the user's Mac
  (`~/arcanum-native-port-data/`). That validation is **deferred → B-081** (§10 aggregate checks, §11 spikes
  MT-*).
- All integers **little-endian** where a binary field is referenced; the Rules tables are **text MES**
  (SA-03), so their row payloads are parsed from the `text` token, not read as binary. **ArcNET does not model
  MagicTech** (no spell/schematic reader) — unlike SA-02..SA-07/SA-17, there is no MIT code to copy here; the
  table layouts below are a *proposed* parse to validate against the data (B-081), not an ArcNET fact.

> **Terminology.** "MagicTech" is the engine's combined name for both halves (FINDINGS §3). "Magick" (the
> game's spelling) = the spell half; "Technology"/"Tech" = the schematic half. A single scalar item of either
> half — a spell or a schematic — is a **MagicTech item**; where a rule applies to both it says "MagicTech
> item", otherwise "spell" or "schematic".

## 1. What MagicTech is (the two halves + the aptitude axis)

Arcanum's character power system has two mirror halves and one axis that trades them off:

- **Magick** — a set of **colleges**, each college a short ordered list of **spells**. A character learns a
  spell by spending a Magickal Aptitude point in its college at the right college rank; higher spells in a
  college require more points invested in that college. Casting a spell costs **fatigue** (§5) and may be
  **maintained** (a persistent drain, §6). (College count, spells-per-college and the learn rule are
  **UNVERIFIED → MT-COLLEGE**, §9; community docs say **16 colleges × 5 spells = 80 spells** but no count is
  observed on this box.)
- **Technology** — a set of **disciplines**, each discipline an ordered list of **degrees**; reaching a degree
  grants a **schematic** (a recipe). A schematic combines **ingredient items** into a **result item** when
  built (§8). Tech has no fatigue cost — it is item-based. (Discipline count, degrees-per-discipline and the
  schematic count are **UNVERIFIED → MT-DISC**; community docs say **8 disciplines × 7 degrees ≈ 56
  schematics** but no count is observed here.)
- **Aptitude** — a single signed scalar per critter (§4): **negative = technological, positive = magickal**,
  `0` = neutral. Investing in Magick pushes it positive, in Tech negative. Aptitude governs the cross-penalty
  (magickal characters make tech devices unreliable, and vice versa) and feeds encounter generation
  (the SA-05 §3.7 per-sector `aptitudeAdjustment` is added to a global aptitude term). The scale bounds and
  effect curve are **UNVERIFIED → MT-APT** (community docs: roughly **−100 … +100**).

The two halves are deliberately symmetric in storage (both are "which items does this critter know, at what
degree/rank") but asymmetric in use (spells cost fatigue and apply effects at cast time; schematics consume
ingredients and produce items at build time). Both are addressed by a **(group, index)** pair (§3.3).

## 2. Where MagicTech data lives

| Datum | Where | Spec | Status |
|---|---|---|---|
| Spell definitions (per spell: college, cost, range, duration kind, resist kind, effect id, eye-candy id, UI art, msg ids) | `Rules\magictech.mes` + `Rules\spelllist.mes` (SA-03 MES) | §3.1/§3.2 | layout UNVERIFIED → MT-SPELLTBL |
| Schematic definitions (per schematic: discipline, degree, ingredient item ids, result item id) | `Rules\schematic.mes` (3-int tuples, exe string) | §3.2/§8 | arity observed; field meaning UNVERIFIED → MT-SCHEMTBL |
| Spell / schematic **display names & descriptions** | generated/rules `.mes` text (SA-03) + UI | §3.1 | text, never into git (LEGAL §3) |
| A critter's **known spells** / **tech degrees** / **aptitude** | object property body (SA-04 §3 / SA-05 instance), bit-selected fields | §4/§7 | field bits UNVERIFIED (SA-04 P1) → MT-OBJFIELD |
| A critter's **active effects** (spell/blessing/curse buffs) | object property body (effect list field) + runtime | §6/§7 | field + record UNVERIFIED → MT-EFFECT |
| **Maintained-spell** set + per-tick fatigue drain | runtime state, persisted in the save object body (§7) | §6 | UNVERIFIED → MT-MAINTAIN |
| Per-sector encounter aptitude bias | `.sec` `aptitudeAdjustment` (SA-05 §3.7) | §4 | SA-05 field (observed name); summation UNVERIFIED → MT-APT |
| Spell visual effects | `*EyeCandy.mes` (FINDINGS §4) + `PlaySpellEyeCandy(104)` | §6 | out of scope (art/FX), name only |

**Reader discipline (matches SA-03 M5 / SA-06 raw-operand / SA-04 wire-type).** B-009's MES reader already
delivers the raw `(index, text)` triples faithfully and losslessly (SA-03 §2/§6). The MagicTech layer sits
**above** it: it re-parses each `text` token of `magictech.mes` / `spelllist.mes` / `schematic.mes` into the
structured row of §3 using the `tig_str` "complex value" convention (SA-03 §6). Until B-081 pins the exact
column grammar, the parser must **keep every unrecognised token verbatim and stop/flag on a row it cannot
map** (never guess a column meaning) — the same fail-safe as the PRO unknown-bit stop (SA-04 §4) and the SCR
unknown-opcode stop (SA-06 §5). Keeping the raw token lets the table round-trip and lets B-081 refine the
column map without a reader rewrite.

## 3. The MagicTech Rules tables (field layout only — no game text)

All three tables are ordinary MES files (SA-03): one entry per `{index}` with a `{text}` token; the `text` is
a per-table tuple/flag-list re-parsed by this layer (SA-03 §6). **The number of columns, their order, and
their units below are a proposed layout to validate against Ziji's data (B-081) — not observed here.** No row
values or names are reproduced; only the shape.

### 3.1 `spelllist.mes` — spell catalogue (one entry per spell)
The spell "table of contents": maps a **spell index** → its college membership + the keys the engine needs to
cast it. Proposed columns (order UNVERIFIED → MT-SPELLTBL):

| Column | Type | Meaning (UNVERIFIED unless noted) |
|---|---|---|
| `spell_index` | MES `{index}` (int) | the entry key; the spell's global number (§3.3) |
| `college` | int | college id this spell belongs to (0..N−1, §1) |
| `college_rank` | int | position within the college (which spell slot, 1-based) — gates learning |
| `name_msg` | int | message id for the display name (resolved against a names `.mes`, SA-03; text never in git) |
| `desc_msg` | int | message id for the description |
| `ui_art` | int | spell-book / character-sheet icon art id (SA-02) |

`spelllist.mes` may instead be a **flat college→spell listing** (college headers + member indices) rather than
one row per spell; which shape it uses is MT-SPELLTBL.

### 3.2 `magictech.mes` — per-spell mechanics (the cast-time row)
The mechanical definition the `CastSpell` path reads for each spell. Proposed columns (UNVERIFIED →
MT-SPELLTBL):

> **Census-resolution (B-081 §10.1, ARC-30):** the real `rules\magictech.mes` holds **25 entries under
> keys [10..34]** — one magick/tech **scale threshold** per line, not per-spell cast rows. The per-spell
> mechanics grammar therefore lives in `spelllist.mes` (MT-SPELLTBL/MT-S1, unverified); the engine keeps
> synthetic cast rows until that grammar resolves and reads the 25 thresholds from the documented keys.

| Column | Type | Meaning (UNVERIFIED) |
|---|---|---|
| `spell_index` | MES `{index}` | same key as `spelllist` (§3.3) |
| `fatigue_cost` | int | base fatigue to cast (§5); `0` ⇒ free (cf. `CastFreeSpell(118)`) |
| `maintain_cost` | int | fatigue per tick while maintained (`0` ⇒ instantaneous, not maintainable, §6) |
| `target_kind` | enum int | self / single-object / point / area / line (§6 effect application) |
| `range` | int | cast range in tiles (`0` ⇒ self/touch) — SA-13 LOS may gate it |
| `duration_kind` | enum int | instantaneous / timed / maintained / permanent-until-dispelled (§6) |
| `duration` | int | timed duration in SA-12 clock units (meaning gated on `duration_kind`) |
| `resist_kind` | enum int | which resistance/save applies, or "unresistable" (§6; cf. the `*Unresistable*` opcodes) |
| `effect_id` | int | the effect/eye-candy applied (§6, ties to `AddEffect(77)` / `PlaySpellEyeCandy(104)`) |
| `min_aptitude` | int | aptitude/college-rank requirement to cast (§4) |

`magictech.mes` and `spelllist.mes` may be the **same** table split by column or two files keyed by the same
index — whether a spell's mechanics and its catalogue entry share the index space is MT-SPELLTBL (likely yes,
§3.3). A column the parser cannot map ⇒ **keep raw + flag** (§2), do not infer units.

### 3.3 `schematic.mes` — tech recipes (3-int tuples, arity observed)
**Observed fact:** the exe string `Read line schematic.mes line %d: %d %d %d` (`fmt-mes.md` §6) shows each
`schematic.mes` entry's `text` token is **three integers**. Their meaning is the only thing UNVERIFIED
(→ MT-SCHEMTBL). The natural reading (to validate) is a recipe triple:

| Field | Type | Meaning (UNVERIFIED → MT-SCHEMTBL) |
|---|---|---|
| int 0 | int | ingredient A — a **proto number** (SA-04) of the first component item |
| int 1 | int | ingredient B — proto number of the second component item |
| int 2 | int | result — proto number of the produced item |

The schematic's **discipline + degree** (which discipline grants it, at what degree) is then either implied by
the entry's `{index}` partition or carried in a *separate* schematic-catalogue table analogous to §3.1. Which
is MT-SCHEMTBL. An "ingredient = proto number" reading is consistent with the SA-04 proto id space but is
UNVERIFIED — the three ints could equally be `{discipline, degree, result}` or carry an item **count**; do not
hard-code the ingredient model until B-081.

### 3.4 Identity & numbering (how a MagicTech item is addressed)
A spell or schematic is addressed by its **table `{index}`** (the MES key), not by name (the same discipline
as SA-06 scripts keyed by number, not filename). A critter "knows" a MagicTech item by storing that index (or
a derived college-rank / degree) in its object body (§4/§7). The **index space partition** — whether spells
and schematics share one id space or use disjoint ranges, and how an index maps to `(college, rank)` /
`(discipline, degree)` — is **UNVERIFIED → MT-NUMBER** (community docs suggest a dense per-college /
per-discipline numbering; not observed here). Treat an unknown index as a valid keyed item, not corruption
(SA-14 §quests discipline), and preserve it verbatim.

## 4. Aptitude (the magick↔tech axis)

A critter carries a single signed **aptitude** scalar (positive = magickal, negative = technological, `0` =
neutral), stored in its object body (§7, field bit UNVERIFIED → MT-OBJFIELD). Observed/derived model
(numbers UNVERIFIED → MT-APT):

- **Investment shifts it:** spending a Magickal Aptitude point in a college increments aptitude toward magick;
  taking a Tech degree increments it toward tech. The exact per-point delta and the scale bounds (community
  docs ≈ **−100 … +100**) are MT-APT.
- **Cross-penalty:** a critter far toward magick makes **technological devices** it uses less reliable (chance
  of malfunction / reduced effect), and a critter far toward tech **resists / fizzles magick** cast on or by
  it. The exact penalty curve (threshold, probability, magnitude) is MT-APT. This is the behaviour the
  `GetMagictechAdjustment(80)` / `GetMagictechAdjustmentEx(91)` opcodes read (SA-06 §5) — the "adjustment" is
  the aptitude-derived modifier a script queries; the opcode names are facts, the returned quantity is
  UNVERIFIED (B-062 ∩ MT-APT).
- **Encounter bias:** the global encounter-aptitude term is nudged by the current sector's signed
  `aptitudeAdjustment` (SA-05 §3.7, an observed field name) **plus** the party's aptitude; this biases which
  random-encounter tables / critters are chosen (SA-18 world map). The summation rule and clamp are MT-APT.
- **Determinism:** aptitude maths is **integer** (no float in sim state, D-025/D-026); the cross-penalty roll
  uses the engine's seeded integer PRNG (SA-06 §11 `Random(37)` discipline), never `rand()`.

## 5. Fatigue cost (the spell resource — Arcanum has no mana pool)

Arcanum's spell resource is **fatigue**, not a separate mana bar. This is grounded in the opcode set: there is
a `GetFatiguePoints(108)` and `HealFatigue(76)` but **no** `GetMana`/`HealMana` opcode, and a dedicated
`CastFreeSpell(118)` ("cast with no fatigue cost") — a "free" variant only makes sense if the normal case
*spends fatigue* (SA-06 §5). So:

- Casting a spell deducts `fatigue_cost` (§3.2) from the caster's current fatigue. A cast that would drop
  fatigue below the floor (community docs: **0 ⇒ the caster collapses / is knocked unconscious**) is either
  blocked or forces the collapse — which, and the exact floor, are **UNVERIFIED → MT-FATIGUE**.
- `CastFreeSpell(118)` / `ActionCastFreeUnresistableSpell(122)` cast with **cost 0** (scripted / item-granted
  casts bypass the fatigue deduction).
- **Maintained** spells add a per-tick `maintain_cost` drain on top (§6).
- The fatigue pool, its regeneration rate, and the collapse rule are the character-system's (SA-15 / stats)
  numbers; this doc only pins that **fatigue is the spell cost** and that `fatigue_cost` / `maintain_cost` are
  the two MagicTech-table columns feeding it (§3.2). The costs' exact units and any aptitude/level scaling are
  MT-FATIGUE.

## 6. Duration, resistance, maintained spells & effect application

### 6.1 Duration kinds
`duration_kind` (§3.2) selects how long a cast spell's effect lasts (values/semantics UNVERIFIED → MT-DUR):

| Kind (proposed) | Meaning | Ends when |
|---|---|---|
| Instantaneous | applies once (e.g. damage/heal) | immediately |
| Timed | lasts `duration` SA-12 clock units | the TimeEvent fires (SA-12) |
| Maintained | persists while the caster keeps it up | caster stops it / runs out of fatigue (§6.3) |
| Permanent-until-dispelled | stays until removed | `RemoveEffect(78)` / `StopSpell(130)` / dispel |

Timed durations schedule their expiry on the **SA-12 TimeEvent queue** (fixed-ms clock, `CallScriptIn`-style),
so a reloaded save resumes them deterministically (§7, SA-17 `TimeEvent.dat`). Duration units and the kind
enumeration are MT-DUR.

### 6.2 Resistance
`resist_kind` (§3.2) selects whether and how a target can resist a spell (model UNVERIFIED → MT-RESIST):

- A **resistable** spell rolls the target's relevant resistance/save (magic resistance, a stat save, or the
  tech-aptitude fizzle of §4) before applying its effect; a resisted spell applies a reduced or null effect.
- An **unresistable** spell bypasses that roll — grounded in the opcode set
  (`CastUnresistableSpell(136)` / `ActionCastUnresistableSpell(121)` / `ActionCastFreeUnresistableSpell(122)`
  and `ApplyUnresistableDamage(138)`, SA-06 §5): the engine distinguishes resistable vs unresistable casts.
- The resist stat, the roll formula, partial-vs-binary resistance, and the aptitude interaction are MT-RESIST.
  Resistance rolls use the seeded integer PRNG (SA-06 §11), never wall-clock randomness.

### 6.3 Maintained spells
A **maintained** spell (duration_kind = Maintained) stays active on the caster's **maintained set** and drains
`maintain_cost` fatigue each SA-12 tick; it ends when the caster stops it (`StopSpell(130)`), dies, or fatigue
can no longer pay the drain (the auto-drop rule is MT-MAINTAIN). The maintained set is surfaced in the UI by
the `Intgame` **spell-maintain indicators** (SA-11 §HUD). The per-tick drain is **integer** and runs on the
fixed-ms logic tick (D-025/D-026, SA-12) — not on the display refresh. Whether a critter has a cap on
simultaneous maintained spells, and the exact drain cadence, are **UNVERIFIED → MT-MAINTAIN**.

### 6.4 Effect application model
A spell (or a blessing/curse/tech device) applies an **effect** to a target object. The effect is the unit the
SA-06 `AddEffect(77)` / `RemoveEffect(78)` opcodes manage, that `ObjIsInfluencedBySpell(35)` /
`ObjHasBodySpell(14)` test, and that the blessing/curse opcodes (`AddBlessing(25)`/`AddCurse(27)`/…) are
specialisations of. Proposed effect model (UNVERIFIED → MT-EFFECT):

- An active effect is a record `{ effect_id, source_spell_index, caster_ref, remaining_duration,
  stacking_key, … }` held in a list field on the **target** object's body (§7), so it persists in the save and
  can be re-evaluated per tick.
- A **body spell** (`ObjHasBodySpell(14)`) is the subclass of effects that modifies the critter's own stats
  while active (e.g. a buff); `ObjIsPolymorphed(12)` / `ObjIsShrunk(13)` / `ObjHasMirrorImage(16)` /
  `ObjIsInvisible(15)` (SA-06 §5.1 conditions) are specific body-spell states a script can test.
- Applying an effect: resolve the target set from the spell's `target_kind` (§3.2) and the SA-06 focus-object
  selectors (SFO_*, SA-06 §4) for scripted casts; for each target, roll resistance (§6.2) unless unresistable,
  then push the effect record and schedule its expiry (§6.1).
- The effect record layout, the stacking/replace rule (does re-casting refresh or stack?), and the
  effect_id → engine-behaviour table are **UNVERIFIED → MT-EFFECT**. Keep unknown effect records **verbatim**
  in the object body when the wire type is known; otherwise use the explicit §7.1 opaque-container
  fallback (SA-04/SA-17), never a guessed effect boundary.

## 7. Save & script links

### 7.1 Object body (SA-04/SA-05)
A critter's MagicTech state — **aptitude**, **known spells**, **tech degrees**, and the **active-effect /
maintained-spell list** — lives in its object property body (SA-04 §3 bit-selected fields; SA-05 instance
variant for map/save objects). The port does **not** define a second codec: these are ordinary object fields
read by the one object reader. Which specific `(objectType, bit)` fields carry them is part of the
still-incomplete SA-04 per-type wire-type table (SA-04 §4 / P1 / B-067) → **MT-OBJFIELD**; until those bits
are confirmed, fields with **known wire types but unknown MagicTech semantics** remain verbatim property
values. An **unknown wire type** must stop decoding and surface a note (SA-04 §4): its size is unknown.
For round-trip only, the caller must explicitly retain the entire independently bounded object/container
payload as opaque bytes, disable interpretation and mutation of that payload, and write it unchanged.
Without a proven container boundary, stop the enclosing load; never guess a field size or resume parsing.

### 7.2 Save state (SA-17)
- The critter object bodies (with their MagicTech fields) persist via the normal save object payloads
  (`mobile/*.mob`, `mobile.md` diffs, `mobile.mdy` dynamics — SA-17 §6).
- **Timed / maintained** spell expiries are scheduled on the **TimeEvent queue**, persisted per-map in
  `TimeEvent.dat` (SA-17 §6.4, layout UNVERIFIED there → SV-TIMEEVENT; the MagicTech link is that a spell's
  timed duration becomes a TimeEvent, so SV-TIMEEVENT ∩ MT-DUR). Preserve `TimeEvent.dat` **verbatim** until
  SA-17 B-070 pins it.
- Global MagicTech flags (e.g. a quest-granted college mastery via `GiveSpellMasteryInCollege(112)`) ride the
  SA-06 global scopes → SA-17 `data.sav`/`data2.sav` (SA-17 §7, SA-14 quests). No MagicTech-specific save
  container exists; it is all object + global state.

### 7.3 Script bridge (SA-06)
The SA-06 opcodes in the Sources list are the **only** way scripts/dialogue touch MagicTech: a `.scr` or
`.dlg` action casts (`CastSpell(48)` / `CastSpellOn(61)` / the free/unresistable variants), stops
(`StopSpell(130)`), grants mastery (`GiveSpellMasteryInCollege(112)`), adds/removes effects
(`AddEffect(77)`/`RemoveEffect(78)`), heals fatigue (`HealFatigue(76)`), or reads the aptitude adjustment
(`GetMagictechAdjustment(80)`); conditions gate on knowing a spell (`KnowsSpell(48)`), college mastery
(`MasteredSpellCollege(49)`), or an active spell/body-spell (`ObjIsInfluencedBySpell(35)`/`ObjHasBodySpell(14)`).
The opcode **operand signatures** (which operand slot carries the spell index vs the target) are SA-06's
central unknown (B-062 S1a) → so the MagicTech handlers for these opcodes are written against the SA-06
host-callback interface and firmed one census-confirmed opcode at a time (SA-06 §11, B-065), **not**
hard-coded here. `StartSchematicUi(129)` opens the crafting UI (§8, SA-11).

### 7.4 Co-op ownership (SA-19/D-058; D-046)
P1 owns story dialogue and story purchases, including spell buying and any crafting route that becomes a
story choice. P2 cannot open, navigate, confirm, cancel or close those surfaces through any input route;
blocked inputs are discarded, never replayed. Automatic script/timed effects remain simulation events and
are not suppressed by this input lockout. Existing permitted companion abilities/items belong to the
controlled character's player, subject to visibility and D-046 turn ownership. Co-op grants no PC
progression privileges: companion learning, tech development and purchase eligibility remain NPC rules,
with unverified routes unresolved under SA-19 SA19-S2 (no new P2 permission).

## 8. Tech schematics / crafting

- Crafting requests follow §7.4: only an already permitted, character-owned recipe/inventory operation
  may commit; personal inspection follows SA-19's one-overlay/P1-priority rule. Entering dialogue or a story
  purchase transfers authority to P1 before committing; a schematic UI label grants no progression right.
- A character knows a schematic once they reach its **discipline degree** (§1); known schematics are listed on
  the character sheet (SA-11) and built in the **schematic UI** (`schematic_ui_create`, SA-11 §2; opened by
  `StartSchematicUi(129)`, SA-06 §5).
- **Building** a schematic consumes its **ingredient items** (the proto-numbered components of the §3.3 tuple)
  from the character's inventory and produces the **result item** (SA-15 inventory governs the item move; this
  doc governs the recipe). Whether a build needs a tool, a skill check, a location, or costs anything beyond
  the ingredients is **UNVERIFIED → MT-CRAFT**.
- Some tech devices **hold charges** and are drained by use (`DrainCharges(135)`, SA-06 §5); a charged tech
  item's behaviour (a "tech spell" effect on use) reuses the §6.4 effect model, gated by the user's aptitude
  cross-penalty (§4). The charge field and recharge rule are MT-CRAFT.
- Tech has **no fatigue cost** (§5) — the cost is the consumed ingredients / charges.

## 9. UNVERIFIED items & named observations

Every number/rule above that cannot be observed on this box is tagged with one of these named observations;
all resolve under **B-081** (§10 aggregate checks on Ziji's Mac + §11 Proton observation). The spec is correct
for structure and round-trips; matching the original's numbers is a table-fill, not an algorithm change.

| Obs | What is UNVERIFIED | Resolves via |
|---|---|---|
| **MT-COLLEGE** | magick college count, spells-per-college, the learn/rank rule (community: 16×5=80) | §10 check 2 + Proton |
| **MT-DISC** | tech discipline count, degrees-per-discipline, schematic count (community: 8×7≈56) | §10 check 3 + Proton |
| **MT-SPELLTBL** | `spelllist.mes` / `magictech.mes` column order, units, and whether they share one table | §10 check 2 |
| **MT-SCHEMTBL** | meaning of the three `schematic.mes` ints (ingredient/result vs discipline/degree; item count) | §10 check 3 |
| **MT-NUMBER** | the spell/schematic index-space partition; index → (college,rank)/(discipline,degree) map | §10 checks 2/3 |
| **MT-APT** | aptitude scale bounds, per-point delta (including whether magick/tech deltas are symmetric), cross-penalty curve, sector-bias summation | §10 check 4 + Proton |
| **MT-FATIGUE** | fatigue cost units, scaling, the collapse floor/rule | §10 check 2 + Proton |
| **MT-DUR** | `duration_kind` enumeration, duration units, TimeEvent scheduling | §10 check 2 + SA-17 SV-TIMEEVENT |
| **MT-RESIST** | resist-kind enumeration, resistance roll formula, partial vs binary | §10 check 2 + Proton |
| **MT-MAINTAIN** | maintained-set cap, per-tick drain cadence, auto-drop-on-empty-fatigue rule | Proton observation |
| **MT-EFFECT** | the active-effect record layout, stacking rule, effect_id → behaviour table | §10 check 5 + Proton |
| **MT-OBJFIELD** | which SA-04 `(objectType,bit)` fields hold aptitude / known-spells / degrees / effects | §10 check 1 (∩ SA-04 P1/B-067) |
| **MT-UAP** | vanilla vs UAP/HighRes payload-schema compatibility and added/removed/overridden spells/schematics | §10 check 6; compare identified installs under B-081 |
| **MT-CRAFT** | build requirements beyond ingredients; the tech-charge field + recharge/use rule | §10 check 3 + Proton |

## 10. Aggregate checks to run on the user's Mac data (B-081)

Run on the Mac where the Rules tables + objects live (`~/arcanum-native-port-data/`, DAT archives + loose
`Rules\`) with a throwaway `/tmp` script kept **outside the repo**; emit **only** the aggregates below (counts
/ histograms / size & range distributions / distinct column shapes) — **never `Rules\*.mes` lines, spell or
schematic text/names, object field values, or save bytes into git** (LEGAL §3/§6). Each check validates a
claim above.

1. **MagicTech object fields (MT-OBJFIELD)** — over all critter protos/instances (SA-04/SA-05), histogram
   which `(objectType, bitIndex)` are set on PC/NPC objects and which plausibly hold aptitude / a known-spell
   bitset / tech degrees / an effect list (cross-ref the SA-04 P1 / B-067 census). Report `(objectType,bit)`
   pairs + set-counts only — no field values.
2. **`spelllist.mes` / `magictech.mes` shape (MT-SPELLTBL/MT-COLLEGE/MT-FATIGUE/MT-DUR/MT-RESIST)** — parse
   each entry's `text` token into integer columns; report: entry count (→ spell count, MT-COLLEGE), the
   **column count distribution** (fixes the row arity), per-column min/max/distinct ranges (not values), and
   whether a "college" column partitions the spells into N groups of fixed size. **No names/descriptions.**
3. **`schematic.mes` shape (MT-SCHEMTBL/MT-DISC/MT-CRAFT)** — confirm the **3-int** arity (exe string, §3.3);
   histogram each of the three ints' ranges and whether int 0/1/2 fall in the proto-number space (cross-ref the
   SA-04 proto id range from B-054); report entry count (→ schematic count) and whether a discipline/degree
   partition is visible. **No tuples emitted.**
4. **Aptitude (MT-APT)** — histogram the critter aptitude field's observed range (→ scale bounds) and the
   per-sector `aptitudeAdjustment` range (SA-05 §3.7); report ranges only.
5. **Effects (MT-EFFECT)** — on saved objects with an active-effect list field, histogram the record size and
   record count per object (→ candidate effect-record width); **no record bytes**.
6. **Table census** — list which `Rules\*.mes` MagicTech tables are present (magictech / spelllist / schematic
   / any `*EyeCandy`), their entry counts; compare separately identified vanilla and UAP/HighRes installs for
   payload-column shapes, object-field coverage and added/removed/changed entries (**MT-UAP**, §12); counts only. Missing a baseline leaves
   compatibility and additions UNVERIFIED; presence in one install proves neither.

### 10.1 Results — Mac census (B-081 run)

Measurements performed on reference Mac install (`<modded>` = UAP 2.0.2 + HighRes 1.5, `<vanilla>` = GOG 1.0.7.4 EN backup). Aggregates outside git per LEGAL §3 & §6.

#### 1. Rules Tables Census & Vanilla-vs-UAP Comparison (`MT-SPELLTBL`, `MT-SCHEMTBL`, `MT-UAP`)
Structural parse of MagicTech rules tables across vanilla and UAP installs:

- **`rules\spelllist.mes` (MT-SPELLTBL):**
  - Entry count: Modded = 1,750 entries, Vanilla = 1,736 entries (net delta = +14).
  - Vanilla → UAP diff: **17 entries added**, **61 entries overridden**, **1,672 entries identical**, 3 entries removed.
  - Key range: [1,000..14,107].
  - Column count distribution: 0 tokens (7), 1 (3), 2 (188), 3 (10), 4 (188), 5 (205), 6 (229), 7 (323), 8 (158), 9 (165), 10 (84), 11 (48), 12 (45), 13 (46), 14 (18), 15 (15), 16 (4), 17 (2), 18 (4), 19 (2), 20 (2), 22 (1), 26 (1), 30 (1), 36 (1).
- **`rules\schematic.mes` (MT-SCHEMTBL):**
  - Entry count: Modded = 889 entries, Vanilla = 882 entries (net delta = +7).
  - Vanilla → UAP diff: **7 entries added** (exactly 1 complete 7-entry schematic), **3 entries overridden**, **879 entries identical**.
  - Key range: [2,000..6,076].
  - Key mod 10 modular pattern: **exactly 127 entries** for each digit 0, 1, 2, 3, 4, 5, 6 (`127 × 7 = 889`). Every schematic definition is structured as a 7-entry record group with keys `[K..K+6]`.
- **`rules\magictech.mes`:**
  - Entry count: Modded = 25 entries, Vanilla = 25 entries (net delta = +0; 25 identical).
  - Key range: [10..34]. Each line defines a core magic/tech scale threshold.

#### 2. Sector Aptitude Adjustment Census (`MT-APT`)
Census across all 2,095 `.sec` sector files in retail VFS:
- Sectors with version ≥ BASIC (`0x00AA0003`, carrying townmap/sound/aptitude block 0003): 1,912 sectors.
- Nonzero `aptitudeAdjustment` sectors: **exactly 24 sectors** (1.25% of BASIC+ sectors).
- Value range: `min = -20` (technological encounter bias) to `max = +40` (magickal encounter bias).
- Nonzero value histogram:
  - `-20`: 2 sectors (strong technological bias)
  - `+8`: 1 sector (mild magickal bias)
  - `+10`: 1 sector
  - `+30`: 19 sectors (standard strong magickal domain bias)
  - `+40`: 1 sector (extreme magickal bias)

## 11. Spikes (unknowns + how to resolve) — all under B-081

| ID | Unknown | Status & Resolution |
|---|---|---|
| MT-S1 | Spell-table column grammar + spell count + fatigue/duration/resist enumerations; MT-UAP differences | **Partially resolved by census [G]:** `spelllist.mes` has 1,750 entries in modded (1,736 in vanilla; +17 added, 61 overridden, 1672 identical); column counts range from 2 to 36 tokens. Per-column semantic decoding requires Proton cast observation. |
| MT-S2 | Schematic tuple meaning + discipline/degree partition + schematic count | **Resolved by census [G]:** `schematic.mes` has 889 entries across exactly 127 schematics, each using a 7-key group [K..K+6] (keys 2000..6076; +7 entries / 1 schematic added in UAP). Component proto id mapping requires Proton craft observation. |
| MT-S3 | Aptitude scale, per-point delta and symmetry, cross-penalty curve, encounter-bias summation | **Partially resolved by census [G]:** sector encounter bias (`aptitudeAdjustment`) confirmed in 24 sectors across [-20..+40] (19 sectors at +30, 2 at -20). Malfunction/fizzle penalty curve requires Proton observation. |
| MT-S4 | Maintained-spell cadence/cap + auto-drop; effect record layout + stacking | **Open (UNVERIFIED — Proton):** observe maintained spell buff and fatigue depletion under Proton. |
| MT-S5 | Which SA-04 object bits hold aptitude/known-spells/degrees/effects | **Open (UNVERIFIED — Proton):** cross-ref critter prototype and save instance property bitsets. |
| MT-S6 | SA-06 MagicTech opcode operand signatures + effects | **Open (UNVERIFIED — Proton):** fold opcode signatures from SA-06 B-062 into opcode handlers. |

## 12. UAP / HighRes differences
- **Resolved by B-081 census [G]:** UAP 2.0.2 preserves the underlying table schemas. In `rules\spelllist.mes`, UAP adds 17 entries, overrides 61, and removes 3, leaving 1,672 identical (net 1,750 vs 1,736). In `rules\schematic.mes`, UAP adds 7 entries (1 schematic) and overrides 3, leaving 879 identical (net 889 vs 882). `rules\magictech.mes` is 100% identical (25 entries). No new unmappable columns or record framing introduced.
- Any UAP-added **opcode** touching MagicTech would surface as an unknown SCT/SAT number (SA-06 §5 stop rule),
  enumerated in B-062 before the tables are extended — not assumed here.
- arcanum-ce is **not** a reference (D-003); any spell/tech rule seen only there is not admitted.

## 13. VIM1S lean impl notes (per `docs/plan/perf-budget.md`, D-034/D-036)
- The MagicTech Rules tables are **small text** — parse `magictech.mes` / `spelllist.mes` / `schematic.mes`
  **once at startup** into compact integer-column arrays (reusing the SA-03 ordered-entry + `index→` lookup,
  `fmt-mes.md` §8); they stay resident within the byte budget (accounted in D-034). No per-cast table reload.
- The cast / effect / aptitude paths are **pure integer/byte work** — no FPU in sim state (D-025/D-026): the
  cross-penalty roll, resistance roll and fatigue maths are integer and use the seeded PRNG (SA-06 §11), so
  the sim trace stays bit-identical across x86_64/aarch64.
- Maintained-spell drain runs on the **fixed-ms logic tick** (SA-12), bounded (iterate the caster's maintained
  set, which is small) — never a per-frame or per-object unbounded scan; no per-tick heap. Timed-spell
  expiries go on the SA-12 TimeEvent queue (one event per timed spell), not a per-tick poll.
- Effect records live on object bodies (§7); apply/remove is O(effects-on-object). Keep unknown effect records
  and unmapped table columns **verbatim** (§2/§6.4) so a load→save round-trips without a full MagicTech model —
  the MES-span / known-wire-type discipline, with §7.1 opaque-container fallback on unknown wire types.

## 14. Worked example — one synthetic spell row + one synthetic schematic row decoded by hand
All values **invented**, derived only from §3 (no game data). These illustrate the *shape* the parser must
produce; the column order/units are MT-SPELLTBL/MT-SCHEMTBL until B-081.

**A `magictech.mes` spell entry** (MES line, SA-03 — the `{text}` re-parsed into §3.2 columns). Suppose
spell index 7 is a timed, resistable single-target spell costing 4 fatigue, range 8 tiles, lasting 30 clock
units, effect id 12:
```
{7}{4 0 1 8 2 30 1 12 0}      ← magictech.mes line 7 (invented integers)
  re-parsed (proposed §3.2 column order):
  spell_index   = 7    (the MES {index}, outside the nine-int payload)
  fatigue_cost  = 4
  maintain_cost = 0        → not maintained
  target_kind   = 1        → single-object
  range         = 8        (tiles; SA-13 LOS gate)
  duration_kind = 2        → timed
  duration      = 30       (SA-12 clock units)
  resist_kind   = 1        → resistable
  effect_id     = 12       (→ AddEffect / PlaySpellEyeCandy)
  min_aptitude  = 0
```
**Decoded meaning:** a resistable single-target spell: on `CastSpellOn(61)` the engine deducts 4 fatigue from
the caster (§5), rolls the target's resistance (§6.2), and on success pushes effect 12 on the target with a
30-unit timed expiry scheduled on the TimeEvent queue (§6.1/§7.2). *The integers are invented; only the
container (MES line) and the "text token = integer tuple re-parse" (SA-03 §6) are facts — the column order is
MT-SPELLTBL.*

**A `schematic.mes` recipe entry** (the observed 3-int tuple, §3.3). Suppose schematic index 4 combines proto
210 + proto 211 into proto 900:
```
{4}{210 211 900}                    ← schematic.mes line 4 (exe string: "%d %d %d")
  re-parsed (proposed §3.3): ingredientA=210, ingredientB=211, result=900  (all proto numbers)
```
**Decoded meaning:** building schematic 4 in the schematic UI (`StartSchematicUi(129)`) consumes one proto-210
item and one proto-211 item from inventory and yields a proto-900 item (§8). *Only the 3-int arity is a fact
(exe string); the ingredient/result reading is MT-SCHEMTBL.*

## 15. Implementer acceptance tests (synthetic fixtures — no game data)
Author these as MES byte buffers / integer rows in a unit test; all values invented, derived only from §3–§8.
They test the MagicTech **layer over** the SA-03 MES reader, not a new file format.

**T-MT-1 — spell row re-parse.** A synthetic `magictech.mes` with the §14 spell entry (index 7, a nine-int
tuple). Assert: the row re-parses into the §3.2 struct with the stated column values; an entry whose `text`
has a **different column count** is kept raw and flagged (not silently truncated/padded) — the §2 fail-safe.

**T-MT-2 — schematic 3-int tuple.** A synthetic `schematic.mes` with `{4}{210 211 900}` and `{5}{3 7 42}`.
Assert: both parse to three ints; a line with **two** or **four** ints is flagged (arity mismatch), not
guessed; the raw token is preserved for round-trip.

**T-MT-3 — unknown column kept verbatim.** A spell row with a trailing token the parser has no column for
(e.g. a tenth int). Assert: the known columns decode, the extra token is retained verbatim and surfaced as
"unmapped" (mirrors SA-06 raw operands / SA-04 unknown bit), and a write reproduces the line byte-for-byte.

**T-MT-4 — fatigue cost deduction (behaviour, mock host).** Over a mock caster with fatigue 10, a
`CastSpell` of `fatigue_cost=4` leaves fatigue 6; a `CastFreeSpell` of the same spell leaves fatigue 10
(cost bypassed, §5). A cast that would drop below the floor is blocked-or-collapses per the MT-FATIGUE flag
(assert the chosen policy is applied consistently, not that a specific original number holds).

**T-MT-5 — maintained drain on the fixed tick.** A maintained spell (`maintain_cost=1`) on a caster with
fatigue 3 drains 1/tick for 3 ticks on the injected SA-12 clock, then auto-drops at 0 (the MT-MAINTAIN policy
under test); assert the drain is integer and identical across two runs (determinism, D-025).

**T-MT-6 — timed effect expiry via TimeEvent.** Casting the §14 timed spell schedules one TimeEvent at
`now + 30`; advancing the injected clock to that tick removes the effect (`RemoveEffect`-equivalent) exactly
once; the effect record round-trips verbatim before expiry (§6.4/§7).

**T-MT-7 — aptitude integer maths.** Inject synthetic policy deltas `magick=+3`, `tech=−2`:
starting at 0, one investment in each yields 1. Assert those explicit deltas and identical cross-penalty
results for an injected integer curve + fixed PRNG seed across two runs (SA-06 §11). Original delta
magnitudes, symmetry and curve remain UNVERIFIED → MT-APT/B-081; determinism does not imply symmetry.

**T-MT-8 — object round-trip with unmapped MagicTech fields.** With a known wire type but unknown
MagicTech semantics, preserve the property bytes and re-save byte-identically. With an unknown wire type,
assert the SA-04 decoder stops and reports it; the explicit §7.1 opaque-container fallback retains and
rewrites the entire independently bounded payload byte-identically without interpreting or editing it.
Without such a boundary, assert the enclosing load stops. Never assert successful structured decoding of
unknown wire types.

**T-MT-9 — co-op MagicTech routing (synthetic policy, SA-19/D-058, D-046).** In real-time and turn-based
fixtures, P2 may cast an existing permitted companion spell or use an existing tech item only for that
character and on its turn. Reject out-of-turn and other-character requests. P1 alone commits story spell
purchases and dialogue choices; interleave P2 cursor/menu/shortcut confirm/cancel inputs and assert no
purchase, progression change or delayed replay from them. An unverified companion learning/purchase route
grants no ability. A permitted companion craft consumes only its inventory once; a story UI preempts it
before commit. Automatic scripted effects still apply to their designated target during story lockout.

> **Note for the impl team.** Build the MagicTech layer now on top of the landed readers: re-parse the three
> Rules tables into integer-column rows over the SA-03 MES reader (keep the raw token, stop/flag on an
> unmappable row — §2); store aptitude / known-spells / tech-degrees / effects as SA-04 object fields through
> the one object reader (known wire types kept verbatim; unknown wire types stop with §7.1 fallback); drive casting/effects through the
> SA-06 host-callback opcodes (firm one census-confirmed opcode at a time, B-065); schedule timed/maintained
> durations on the SA-12 clock/TimeEvent; persist via SA-17 object + global state. Do **not** hard-code any
> table column meaning, count, or formula until B-081 — the raw-token / known-wire-type / opaque-container discipline preserves
> bytes without claiming unknown fields were decoded, exactly like the ART file-order index (A6), the PRO wire-type
> resolver (P1), and the SCR raw operands (S1a).
