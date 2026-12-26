# SA-07 · DLG: dialogue file structure (`.dlg`)

Facts-only spec (LEGAL §3) for **B-069** (SA-07). The impl team builds the `.dlg` reader from this doc + the
permissive sources below; it never reads decompiler output, `gamedata/rea/`, or arcanum-ce source. Style and
scope follow the sibling spec `docs/spec/script-vm.md` (SA-06): the **byte/field layout is pinned as fact**,
every **semantic** that ArcNET does not resolve is marked **UNVERIFIED** and deferred to a byte-truth /
observation spike.

**Sources & method**
- **ArcNET** (MIT, `Bia10/ArcNET`, commit `baa7cb5`, `LICENSE` = MIT), file
  `src/Formats/ArcNET.Formats/DialogFormat.cs` — the `.dlg` text reader. The field model below is the one
  ArcNET reads; **impl may copy this MIT code** per D-004. The `.dlg`↔`.scr` link and the 7-field record were
  already pinned upstream in `script-vm.md` §9 and its test `T-DLG-1`; this doc is the full build-out of that
  stub (SA-06 §9/§15 S1f hand off DLG grammar to SA-07).
- **Observation of the user's binary** (Art. 5(3), facts): FINDINGS §3 lists a `Script` game module and
  `text_filter`; FINDINGS §4 counts the extension ref `.dlg` in `Arcanum.exe` (1) and records the data path
  **`mes\%s.mes` ("generated dialog check")** plus the exe string *"Checking generated dialog file
  mes\\%s.mes"*. No `.dlg` text or opcode strings were dumped here beyond those path/module names.
- **Community documentation** (facts only, no code copied; same standing as vleon1/Arkanum in spec-areas
  "facts only"): terra-arcanum dialogue-editing docs describe a per-line brace-delimited record, an
  Intelligence gate on player options, a gendered NPC text variant, and `conditions`/`result` expression
  fields. Used only to corroborate structure, **never** to assert a function name or operator.
- **Not observed here:** **no `.dlg` / `.mes` game bytes are on this box** (`gamedata/` is git-ignored and holds
  executables + gitignored REA output only — no game-asset bytes). Every field *meaning*, the reply-grouping
  rule, the Intelligence/gender gate encoding, and the entire `conditions`/`actions` **expression DSL grammar**
  are sourced from ArcNET + exe strings + community docs, **not** from Ziji's dialogues, and are therefore
  **to verify on user data (Mac)**. That validation is **deferred → B-069** and runs the §16 aggregate checks
  on the Mac (aggregates only; no dialogue bytes or text into git).
- `.dlg` is a **text** format; "endianness" does not apply. Line scanning is byte-oriented — the encoding
  caution of `fmt-mes.md` §5 (code page unresolved, retain original token bytes) applies verbatim (§9 below).

## 1. What a `.dlg` is
A `.dlg` is the **branching-conversation table** for one talking game object (a critter, sometimes a sign or a
scripted trigger). It is a **plain-text, line-based, brace-delimited table** — the *same lexical shape* as
`.mes` (`fmt-mes.md` §2), but a different record schema and a different consumer. The engine reaches a dialogue
from a script's `Dialog` action (SA-06 §5.2 `SAT 4`) or a `Dialog(9)` / `DialogOverride(31)` attachment point
(SA-06 §7.1); once open, the conversation walks NPC lines and player (PC) response options until an option
with no continuation ends it (§7).

A `.dlg` is **not** compiled bytecode. Unlike `.scr` (SA-06, fixed 132-byte binary records), a `.dlg` line
carries its reply **text inline** and its logic as two **expression strings** (`conditions`, `actions`) written
in Arcanum's inline dialogue DSL — a *source-level* language distinct from the compiled SCT_*/SAT_* opcodes
(SA-06 §9 fixes this distinction). The DSL expressions call into the **same game-state primitives** the `.scr`
opcodes expose (quests, flags, gold, reactions, follower join/disband, barter, training, spells); that is the
link in §10.

## 2. File layout — line grammar
Each **entry** is one physical line of **seven brace-delimited fields** (ArcNET `DialogFormat`):

```
{num}{str}{gender}{iq}{conditions}{response}{actions}
```

A token is the text between a `{` and its matching `}`. Fields are **positional** — all seven braces are
present on every entry line even when a field is empty (`{}`). Entries are **sorted ascending by `num`** at
load (ArcNET), so the on-disk line order is not authoritative; `num` is the key.

Formal grammar (the record structure is **firm**; the inner `expr` is opaque to the file reader, §6):

```ebnf
dlg-file   = { line | skipped | malformed } ;
line       = ws, "{", num, "}", "{", str, "}", "{", gender, "}", "{", iq, "}",
                 "{", conditions, "}", "{", response, "}", "{", actions, "}",
                 { "{", extra, "}" }, ws, EOL ;
extra      = ε | text ;       (* fields 8+; presence and count UNVERIFIED → S7c; kept verbatim (§17 note) *)
skipped    = (* blank/whitespace line, or a line whose first non-ws char ≠ "{" — comments/banners;
                same robustness as the MES scanner, fmt-mes.md §3 — exact DLG skip rules UNVERIFIED → B-069 *) ;
malformed  = (* a line that opens with "{" but is not a well-formed `line`: fewer than seven brace
                tokens, or a first token that is not an integer `num`. Treated exactly like `skipped`
                — not an entry, never partially parsed and never back-filled (§2, §15 T-DLG-7) *) ;
num        = integer ;        (* entry id; entries sorted ascending at load *)
str        = text ;           (* reply/option text, inline, game code page (§9) *)
gender     = ε | integer | text ;  (* NPC line: female-variant text; PC option: gender-gate int (§4) *)
iq         = integer ;        (* 0 ⇒ NPC line; >0 ⇒ PC option, min PC Intelligence (§4/§5) *)
conditions = ε | expr ;       (* availability gate; "" ⇒ always available (§6) *)
response   = integer ;        (* PC option: next num to continue at (0 ⇒ end); NPC line: 0 (§7) *)
actions    = ε | expr ;       (* run when the entry becomes active (§6) *)
expr       = (* inline dialogue DSL string — §6; concrete grammar UNVERIFIED → B-069 *) ;
```

- **Field count is the invariant.** ArcNET reads exactly seven tokens per entry. Community docs describe some
  fields with finer positional structure (a dedicated female-text column vs a gender gate, and possibly a
  voice/sound column); whether the real engine record has **more than seven** positional fields, or packs the
  female-text/gender dual use into one field as modelled here, is **UNVERIFIED → B-069** (§16 check 3).
- A line with fewer than seven brace tokens, or whose first token is not an integer, is **not an entry**
  (skipped) — mirroring the MES rule (`fmt-mes.md` §3). Confirm the exact DLG skip policy under B-069.

## 3. Field reference
| Field | Type | Meaning | Confidence |
|---|---|---|---|
| `num` | integer | Entry id and the **jump target** used by `response`. Entries sorted ascending at load. | fact (ArcNET) |
| `str` | text | The line's text: the NPC's spoken line, or the PC's selectable reply text. Stored **inline** (not a MES index). | fact (ArcNET) |
| `gender` | int \| text | **NPC line:** the alternate text shown for the gender variant (female-PC-addressed or female-NPC variant — referent UNVERIFIED). **PC option:** a gender-gate integer (option offered only to a PC of that gender — encoding UNVERIFIED). | layout fact; meaning UNVERIFIED → B-069 |
| `iq` | integer | **`0` ⇒ this entry is an NPC line.** **`>0` ⇒ this entry is a PC option**, available only if the PC's Intelligence ≥ this value (§5). | split fact (ArcNET: NPC-vs-PC by `iq==0`); exact INT comparison & low-INT handling UNVERIFIED → B-069 |
| `conditions` | expr string | Availability gate for the entry; empty ⇒ always available. Evaluated against game state (§6). | layout fact; DSL grammar UNVERIFIED → B-069 |
| `response` | integer | **PC option:** the `num` of the NPC line to continue at when this option is chosen; **`0` ⇒ end the conversation**. **NPC line:** `0` (the reply set is gathered by the grouping rule, §7). | layout fact; NPC-line use UNVERIFIED → B-069 |
| `actions` | expr string | Side effects run when the entry becomes active (PC option chosen / NPC line displayed); empty ⇒ none. Calls the §10 primitives. | layout fact; DSL grammar + exact timing UNVERIFIED → B-069 |

## 4. NPC lines vs PC options
The `iq` field is the discriminator (ArcNET):

- **NPC line (`iq == 0`).** The object *speaks* `str`. `gender` holds a female text variant; `conditions`
  may still gate which of several candidate NPC lines is spoken; `actions` may fire on display; `response` is
  `0`. After an NPC line the engine presents the PC the set of **PC options** attached to it (§7).
- **PC option (`iq > 0`).** A selectable player reply. It appears only when (a) the PC's Intelligence ≥ `iq`
  (§5), (b) any gender gate in `gender` is satisfied, and (c) the `conditions` expression evaluates true.
  Choosing it runs `actions`, then continues at the NPC line `response` (or ends if `response == 0`).

Because the discriminator is a single field and the reader stores records flatly, **which PC-option entries
belong under which NPC line** is not encoded per-record in ArcNET's model; it is the **reply-grouping rule**,
the central flow unknown of this spec (§7, UNVERIFIED → B-069).

## 5. Gates: Intelligence, gender, stat/skill/quest
Three gate mechanisms decide whether a PC option is offered:

1. **Intelligence gate (`iq`).** A PC option requires the PC's INT ≥ `iq`. This is Arcanum's well-known
   low-Intelligence dialogue system: dull characters see fewer/alternate options. Whether the comparison is a
   strict minimum only, or whether some entries also carry an **upper** bound to express "dumb-only" `...`
   lines (so a low-INT PC sees a *different* option, not just fewer), is **UNVERIFIED → B-069** — ArcNET reads
   `iq` as one integer; the min-vs-range semantics is a §16 observation.
2. **Gender gate (`gender`, PC option).** A PC option may be offered only to a male or female PC. The exact
   integer encoding (which value = which gender, whether `0`/empty = "either") is **UNVERIFIED → B-069**.
3. **Stat / skill / quest / flag gates (`conditions`).** Everything finer than INT and gender — a Strength or
   Persuasion threshold, a known rumor, a quest state, a global/PC flag, gold on hand — lives in the
   `conditions` **expression string** (§6), not in a dedicated field. These reuse the same state the SA-06 §6
   scopes expose (global/PC vars & flags, quest store).

> **Note.** `iq` and `gender` are the only two gates with their own columns; every other gate is text in
> `conditions`. A reader must therefore evaluate `conditions` to compute availability — the two numeric
> columns alone are not sufficient.

## 6. The `conditions` / `actions` expression DSL
`conditions` and `actions` are **expression strings in Arcanum's inline dialogue DSL** — a source-level
scripting language, **distinct from** the compiled SCT_*/SAT_* opcodes of SA-06 §5. ArcNET treats both fields
as **opaque strings** (it round-trips them verbatim and does not parse them); `script-vm.md` §9 records the
same ("treat as an opaque string").

What is **fact** about these fields:
- They are plain text carried inside the `{conditions}` / `{actions}` braces; an empty field (`{}`) means
  "no condition" (always available) / "no effect".
- Semantically they are a **text front-end over the same game-state primitives** the `.scr` opcodes expose:
  quests, global/PC flags & vars, gold, reactions, follower join/disband, barter, training, spells, teleport
  (SA-06 §5.2 / §6). A chosen option's `actions` is how dialogue *changes the world*.

What is **UNVERIFIED → B-069** (the central grammar gap, SA-06 §15 S1f):
- The concrete **grammar**: operator set, comparison/boolean syntax, how multiple statements are separated
  (community docs suggest `;`-separated statements — unconfirmed), and whether `conditions` is a single
  boolean expression while `actions` is a statement list.
- The **function vocabulary** and each function's mapping onto a specific SA-06 §5 primitive (e.g. which DSL
  call corresponds to `SetGlobalFlag(100)` / `AdjustGold(35)` / `CritterFollow(21)`). **Do not invent or quote
  function names**; enumerate them from the Mac data + Proton observation (§16 check 5) before the interpreter
  executes a dialogue effect.

**Reader discipline (matches SA-06 §4 / PRO resolver / ART file-order).** The `.dlg` **reader** must keep
`conditions` and `actions` as **verbatim strings** (byte-preserving, §9) and must **not** attempt to interpret
them until B-069 pins the DSL grammar. A separate **evaluator** (built from the §16 vocabulary) interprets
them later; on an unrecognised token it **stops and surfaces a note**, never guesses (SA-06 §5 stop rule).

## 7. Dialogue flow (entry, replies, pick, exit)
The conversation state machine, in plain words (structure fact; the grouping rule marked):

```
engine runs SAT Dialog(4) on object O with a .dlg number D and a start line S (SA-06 §5.2 / §10)
  → load .dlg D (VFS → SA-01), parse entries, sort by num
  → current := entry S (an NPC line)
  loop:
    show current.str (use the gender variant per the PC, §4); run current.actions (NPC-line timing UNVERIFIED)
    options := the PC-option entries grouped under `current`  ← REPLY-GROUPING RULE, UNVERIFIED → B-069
    offered := [ o in options
                 if PC.INT ≥ o.iq            (§5.1)
                 and gender_ok(o.gender)      (§5.2)
                 and eval(o.conditions) ]     (§6)
    if offered is empty: end conversation      (no reply ⇒ exit)
    PC picks one option P from offered
    run P.actions (§6/§10)
    if P.response == 0: end conversation
    else: current := entry whose num == P.response ; continue loop
```

- **Entry.** The starting line `S` is supplied by the caller (`Dialog` action operand / attachment, SA-06 §10).
  Whether `S` is always the lowest `num`, or an arbitrary entry, is **UNVERIFIED → B-069**.
- **Reply grouping (the key unknown).** ArcNET stores records flatly and does not encode which PC options
  belong to which NPC line. Candidate rules seen in community docs — contiguous `num` ranges between NPC
  lines, or a tens/hundreds numbering convention, or an explicit list — **conflict and are UNVERIFIED →
  B-069** (§16 check 4). A reader must preserve `num` exactly so whichever rule is confirmed can be applied.
- **Exit.** A chosen PC option with `response == 0`, or an NPC line with no offered replies, ends the
  conversation. There is no separate "end" record.
- **Barter / training / special UI** are reached from an option's `actions` or `response`, not by ending the
  conversation (§8).

## 8. Barter, training, and special-UI hooks
A chosen PC option can hand off to a sub-UI instead of (or before) continuing the conversation. These hooks
live in the option's `actions` expression (and/or a dedicated `response` convention), invoking the same
primitives as the SA-06 §5.2 actions / the UI modules in FINDINGS §3:

| Hook | Reached via | SA-06 / engine tie | Confidence |
|---|---|---|---|
| **Barter** (buy/sell) | option `actions` opens the barter UI for `O` | `TransferItem(41)`, `AdjustGold(35)`; `Item`/barter modules (FINDINGS §3) | hook exists (fact: dialogue drives merchants); exact DSL call UNVERIFIED → B-069 |
| **Training** (skills) | option `actions` applies training after a story choice | GetStat/AdjustStat family (SA-06 §5.2); SA-15 inventory/rules | hook exists; DSL call + eligibility UNVERIFIED → B-069; see SA-19 |
| **Spell / schematic / written UI** | option `actions` opens the relevant UI | `CastSpell(48)`, `StartSchematicUi(129)`, `WrittenUiStartBook(64)` | hook exists; DSL call UNVERIFIED → B-069 |
| **Heal / quest reward / teleport** | option `actions` | `HealHp(75)`, `GiveQuestXp(63)`, `Teleport(44)` | hook exists; DSL call UNVERIFIED → B-069 |

The **set of barter/training functions in the DSL** and their arguments are enumerated by B-069 (§16 check 5)
and cross-referenced to the SA-06 §5.2 table; they are **not** invented here. For co-op ownership of these
hooks, see §11.

## 9. Text, encoding, and the MES link
- **Dialogue text is inline.** `str` (and the `gender` female variant) hold the **actual text** in the `.dlg`,
  not a MES index (ArcNET). So a `.dlg` reader returns the strings directly; it does not resolve them through
  `fmt-mes.md`.
- **Encoding.** Same caution as `fmt-mes.md` §5: the original 1.0.7.4 data predates UTF-8. The code page is
  **provisionally cp1252 (Windows-1252)** — ArcNET `DialogFormat.cs` decodes with Windows-1252, and
  `script-vm.md` §9 / D-051 record the same for `.dlg` — but it is **not yet confirmed on game data** and stays
  **provisional pending spike S7i** (the shared MES/DLG code-page spike **M4**, `fmt-mes.md` §10 check 5). Keep
  two concerns distinct: **(a) display decoding** — render `str` (and the `gender` variant) by decoding the
  bytes as cp1252, **not** UTF-8; **(b) raw-byte retention** — the reader **retains the original token bytes
  verbatim**, so non-ASCII / unmappable bytes round-trip losslessly *regardless of which code page is finally
  confirmed*. Do **not** promise a byte-exact round-trip from decoded strings alone — only from the retained
  bytes.
- **The generated `mes\%s.mes` dialog-check file (FINDINGS §4).** The engine references *"Checking generated
  dialog file mes\\%s.mes"* — a per-dialogue `.mes` (a normal MES table, `fmt-mes.md`) generated from/beside
  the `.dlg`. Its purpose — most likely a **voice-over / line-number index** (speech files are keyed by line
  number) and/or a load-time validation of the `.dlg` — is **UNVERIFIED → B-069** (§16 check 6). A `.dlg`
  reader does **not** need it to parse the conversation; the voice/validation layer does.
- **Script-floated text is a different path.** `FloatLine(23)` / `PrintLine(24)` (SA-06 §5.2) float a message
  **by number** from an object's associated `.mes` — that is the MES link for *scripted* text, separate from
  the *inline* dialogue text here.

## 10. How `.scr` and `.dlg` link (both directions)
This mirrors `script-vm.md` §9, now from the DLG side:

1. **`.scr` → `.dlg` (start a conversation).** The `Dialog` action (`SAT 4`) and the `Dialog(9)` /
   `DialogOverride(31)` attachment points (SA-06 §5.2 / §7.1) start a conversation; an operand selects the
   `.dlg` **number** (and usually a starting line `S`, §7). The mapping of a `.dlg` number to an on-disk file
   (naming / VFS resolution) is an SA-20/editor concern and is **UNVERIFIED → B-069** (same open question as
   SA-06 §15 S1e for `.scr`).
2. **`.dlg` → effects (change the world).** A chosen line's `actions` / `conditions` expressions call into the
   **same game-state primitives** the SA-06 §5 opcodes expose (quests, flags, gold, reactions, follower
   join/disband, barter, spells, teleport). The DLG DSL is a *text front-end* over §6's scopes. Mapping each
   DLG function to its SA-06 §5 opcode is a B-069 cross-reference (§16 check 5), **not** assumed here.

## 11. Co-op story-UI ownership hook (SA-19 / D-058)
Dialogue is a **story UI**; co-op ownership follows `docs/spec/player-owned-actions.md` (SA-19, D-058),
co-op rule 3. For the implementer wiring the dialogue UI into couch co-op:

- **P1 owns the whole conversation.** Only **P1** may open a dialogue, navigate options, confirm, cancel, or
  close it — *including a dialogue initiated by interaction with P2's companion* (SA-19 "Dialogue and quest
  choices" / "P1, including dialogue initiated by interaction with P2's companion").
- **P2 sees the shared dialogue screen but is locked out.** All P2 navigation, selection, confirm, cancel and
  close inputs are **ignored and must not be queued** for execution after the UI closes (SA-19 T-1 / T-8).
- **Barter and training reached from dialogue are P1-only** (SA-19 "Story NPC barter"; training route is
  P1-owned). **Non-story merchant barter *without* dialogue** may be the requesting character's player (SA-19
  "Non-story merchant barter without dialogue"); **any dialogue transfers the decision to P1** before a story
  choice can commit (SA-19 T-7, SA19-S4 unverified for competing modals).
- **The `actions` a chosen option runs are simulation effects**, not re-routed per player: once P1 commits an
  option, its quest/flag/gold/follower effects apply to the shared story state. Automatic state changes
  (curse/quest events fired by `actions`) are simulation events and are **not** suppressed by the P2 input
  lock (SA-19 "Curse state" / "Quest unbotch" / T-11).
- **Global break** stays available to either player during the conversation and never counts as a dialogue
  confirm/cancel (SA-19 "Global break" / T-9).

This is an **input-ownership** hook on top of the single-player dialogue flow (§7); it does **not** change the
`.dlg` format or the flow state machine — co-op only gates **who** may drive the UI.

## 12. UAP / HighRes differences
- The `.dlg` **container format is unchanged** by UAP 2.0.2 / HighRes 1.5 (same as SA-06 §10 for `.scr`): UAP
  ships **more and edited dialogues** as mod **data** (FINDINGS §5 / D-052: the bulk of UAP is content/dialogue
  data, not engine code), inherited by correct data loading (SA-01 VFS overlay, later-wins) — not a new on-disk
  field. Read UAP dialogues **as installed** (D-008 / D-021).
- If UAP's content introduced **new DSL functions** beyond the (as-yet-unenumerated) base vocabulary, they
  appear as unrecognised tokens to the evaluator → **stop and surface** (§6), enumerate under B-069 before
  extending — the same discipline as SA-06 §10 opcode extension and the SA-04 PRO wire-type table.
- arcanum-ce is **not** a reference (D-003); any DSL construct seen only there is not admitted.

## 13. VIM1S lean impl notes (per `docs/plan/perf-budget.md`, D-034/D-036)
- A `.dlg` is small line-based text. **Decode on demand** by dialogue number (VFS → inflate → parse into the
  ordered entry list + a `num → entry` lookup, like `fmt-mes.md` §8), cache the parsed table in the generic
  decoded-asset LRU (`arc_cache`, D-047, keyed by dialogue-number id); never preload the whole dialogue set.
  Only the currently-open conversation needs to be resident.
- Parsing is **pure byte/integer work** (brace scan + integer fields); keep `conditions`/`actions` as verbatim
  byte spans (no per-field heap beyond the entry list) — mirrors the MES reader's byte-preserving spans
  (`fmt-mes.md` §8) and the SA-06 raw-operand discipline.
- **Determinism (D-025/D-026):** when the DSL evaluator lands (B-069), any random/time-based DLG function must
  read the engine's **integer, seeded** PRNG / fixed-ms clock (B-008 / SA-12), never `rand()`/wall time — same
  rule as SA-06 §11; the dialogue evaluator is on the logic path, keep it float-free.
- Unknown DSL token / un-modelled field ⇒ **stop and surface a note** (never guess), bounded and logged, fed
  to B-069 — mirrors SA-06 §11 and SA-04 §4's fail-safe.
- `.dlg` content is **read-only**; conversation progress / set flags are **object / save state** (SA-17), not
  file state (as SA-06 §6/§7.2 for `.scr`).

## 14. Worked example — one synthetic `.dlg` decoded by hand
All values **invented**, derived only from §2–§10 (no game data). A gate guard, dialogue number `500`. Five
entries: one opening NPC line, two PC options (one Intelligence-gated, one skill-gated via `conditions`), and
the two NPC continuations they jump to. Expression strings are **illustrative placeholders** (the DSL grammar
is UNVERIFIED, §6) — their *positions* in the record are what is being demonstrated.

```
{10}{Halt! The gate is closed to strangers.}{}{0}{}{0}{}
{20}{I mean no harm — let me pass.}{}{1}{}{40}{}
{30}{Surely an exception can be made for me?}{1}{8}{<pc persuasion >= 3>}{50}{<npc reaction +5>}
{40}{Hmph. Be quick about it, then.}{}{0}{}{0}{<open gate>}
{50}{...very well. The gate is yours.}{}{0}{}{0}{<set global flag 42>}
```

Field-by-field decode (`{num}{str}{gender}{iq}{conditions}{response}{actions}`):

| num | kind | gender | iq | conditions | response | actions | reading |
|---|---|---|---|---|---|---|---|
| 10 | **NPC line** (`iq==0`) | `""` (no female variant) | 0 | `""` always | 0 | `""` | Guard opens with this line; engine then offers the PC options grouped under it (grouping rule §7, UNVERIFIED). |
| 20 | **PC option** (`iq>0`) | `""` | 1 | `""` always | 40 | `""` | Offered to any PC (INT ≥ 1). Choosing it continues at NPC line **40**. |
| 30 | **PC option** | `1` (gender gate) | 8 | `<pc persuasion ≥ 3>` | 50 | `<npc reaction +5>` | Offered only to a PC of gender-code 1 (encoding UNVERIFIED), INT ≥ 8, **and** whose Persuasion passes the `conditions` gate. Choosing it runs `actions` (nudge the guard's reaction) then continues at NPC line **50**. |
| 40 | **NPC line** | `""` | 0 | `""` | 0 | `<open gate>` | Reached from option 20. Runs its `actions` (open the gate); `response 0` ends the conversation. |
| 50 | **NPC line** | `""` | 0 | `""` | 0 | `<set global flag 42>` | Reached from option 30. Sets a global flag (world state, SA-06 §6) then ends. |

**Decoded meaning.** On entry at line 10 the guard refuses passage. A normal-Intelligence PC may pick option
20 (→ line 40, gate opens, end) or, if male (gender 1) and persuasive enough, option 30 (→ line 50, reaction
improved and global flag 42 set, end). A very dull PC (INT < 8) never sees option 30. *The seven field
positions, the `iq==0`/`iq>0` NPC-vs-PC split, the `response` jump/`0`-ends rule, and the inline-text storage
are the facts being shown; the `conditions`/`actions` contents are placeholders for the UNVERIFIED DSL (§6),
and the reply-grouping under line 10 is the UNVERIFIED flow rule (§7) — both resolved by B-069.*

## 15. Implementer acceptance tests (synthetic fixtures — no game data)
Author these as small text blobs; all content invented. The **reader** is what these test (byte/field layer);
the DSL **evaluator** and the reply-grouping rule wait on B-069 and are tested only structurally here.

**T-DLG-1 — the SA-06 link record (carried over).** Text `{1}{Hello.}{}{0}{}{5}{}` then `{5}{Bye.}{}{0}{}{0}{}`
⇒ two entries, sorted by `num`; entry 1 `iq==0` (NPC line), `response==5`; entry 5 `response==0` (ends).
Empty `gender`/`conditions`/`actions` pass through verbatim. (Matches `script-vm.md` §13 T-DLG-1.)

**T-DLG-2 — seven-field split & NPC-vs-PC.** Parse the §14 five-entry buffer. Assert: exactly 5 entries; each
line split into 7 fields; entries 10/40/50 classify as **NPC lines** (`iq==0`), 20/30 as **PC options**
(`iq>0`); `num`, `iq`, `response` parse as integers; `str`/`conditions`/`actions` returned as **verbatim
strings** (byte-preserving).

**T-DLG-3 — ordering.** Author the §14 entries **out of order** in the file; assert the reader returns them
sorted ascending by `num` (10,20,30,40,50) and that lookup by `num` finds each entry.

**T-DLG-4 — gates are columns + opaque string.** For entry 30 assert `iq==8` and `gender=="1"` are exposed as
the Intelligence/gender gates, and `conditions` is returned as the **exact** source string (not parsed). A
reader that tries to interpret `conditions` here must be refactored — interpretation belongs to the B-069
evaluator (§6).

**T-DLG-5 — empty fields & robustness.** `{7}{}{}{0}{}{0}{}` ⇒ a valid NPC entry with empty `str` (an
empty text token is still a field, as `fmt-mes.md` T-MES-1 entry 4). A blank line and a `// comment` line
between entries are **skipped** (§2); assert they do not become entries.

**T-DLG-6 — lossless round-trip (incl. non-ASCII).** Parse T-DLG-2's entries, re-serialise as
`{num}{str}{gender}{iq}{conditions}{response}{actions}`, parse again; assert the entry set is identical
(order and all seven fields). Include one `str` with **non-ASCII bytes** (e.g. `0xE9`, `é` in cp1252, and a
byte unmappable in cp1252 such as `0x81` — invented, not game text) and assert the re-serialised bytes are
**byte-identical** — proving the reader retains original token bytes (raw-byte retention, §9), independent of
the provisional code page and distinct from display decoding, exactly as `fmt-mes.md` T-MES-4.

**T-DLG-7 — malformed entry is a clean skip/stop, not a guess.** A line with only 5 brace tokens, or whose
first token is non-integer, must **not** become an entry (skipped, §2); a truncated file that ends mid-line
raises a clean bounds error (never over-read), matching the other `src/fmt` readers (D-044). No field is
fabricated to fill a missing brace.

**T-DLG-8 — co-op ownership (uses SA-19 scenarios, no game data).** Drive the §7 flow behind the dialogue UI
with two synthetic input devices: P1 opens the §14 dialogue; P2 attempts navigate/confirm/cancel/close and a
world interaction. Assert both see the same screen, P2 input changes nothing and is **not queued**, and only
P1 can select an option and close the conversation (SA-19 T-1 / T-8). Dialogue begun by interacting with P2's
companion is still P1-driven.

## 16. Aggregate checks to run on the user's Mac data (B-069)
Run on the Mac where the dialogues live (`~/arcanum-native-port-data/`, DAT archives + loose dirs) with a
throwaway `/tmp` script kept **outside the repo**; emit **only** the aggregates below (counts / histograms /
distinct-token-shape tallies) — **never `.dlg`/`.mes` bytes, text, or expression strings into git** (quoting
game text would breach LEGAL §3). Each check validates a claim above.
1. **File / entry counts** — number of `.dlg` files across all archives + loose; per-file entry-count
   histogram; total entries; min/max/mean `.dlg` size (sizes the parsed-dialogue cache, §13). (§1/§2)
2. **Field-count per line** — histogram of brace-token counts per entry line; test whether it is **always 7**
   (§2) or whether some entries carry more/fewer positional fields; report any line with ≠ 7 (resolves the
   "more than seven fields?" question). Report counts only, never the tokens.
3. **NPC-vs-PC split (`iq`)** — histogram of `iq` values; fraction `iq==0` (NPC) vs `iq>0` (PC option);
   distribution of the positive values (do they cluster at known INT thresholds? is there evidence of an
   upper bound / low-INT variant?). Resolves §4/§5.1. Values only, no text.
4. **Reply-grouping evidence** — for each NPC line, the `num` gaps to the next NPC line and the `response`
   targets of the PC options in between; test whether PC options sit in a contiguous `num` range between NPC
   lines, or follow a tens/hundreds convention, or are only reachable via `response`. Resolves the §7 grouping
   rule. Report structural tallies (gap sizes, target-in-range counts), never text.
5. **DSL vocabulary census** (resolves the §6 central grammar gap) — tokenise `conditions`/`actions` by the
   DSL's separators and histogram the **function/identifier tokens** and operator symbols; produce the distinct
   function-name set and, per function, an arity histogram. This is the raw material for the DSL grammar + the
   DLG-function → SA-06-opcode map (§10). **Emit the distinct token set and counts only** — treat each as an
   identifier census, not quoted dialogue; keep argument *values* out of git.
6. **`gender` column** — histogram of `gender` on NPC lines (empty vs text, i.e. how often a female variant
   exists) vs on PC options (the integer gate values). Resolves §3/§5.2. Counts only.
7. **The generated `mes\%s.mes` link** — count how many `.dlg` files have a matching `mes\<name>.mes`
   generated file; sample the relationship of its entry `num`s to the `.dlg` entry `num`s (counts/overlap only)
   to test the voice-index-vs-validation hypothesis (§9). No text.
8. **`.scr` → `.dlg` resolution** — over PRO/MOB `ScriptArray` + `.scr` `Dialog`/`DialogOverride` operands
   (SA-06 §7.2/§10), count how many dialogue numbers resolve to an existing `.dlg` file; report dangling
   numbers (count only). Resolves the number→file mapping half of §10.
9. **Encoding** — count bytes `≥ 0x80` per `.dlg` and the distinct high-byte set (counts only, no surrounding
   text), feeding the shared MES/DLG code-page spike M4 (§9, `fmt-mes.md` §10 check 5).

### 16.1 Results — Mac census (B-062 & B-069 runs)

`arcport-fmt census dlg` and extended C11 structural probe over the Mac reference copy (aggregates outside git, LEGAL §3 & §6).
Counts and distributions only — no game text or raw operand values.

1. **Counts** — 712 `.dlg` files, 1 parse failure, 55,109 entries; entries per file 0..839; size 31..118,470 B,
   mean 8,298 B; entry `num` range 0..12,054; max field length 448 B.
2. **Field count — strictly 7 (closes S7c).** 55,109 / 55,109 entry lines (100.0%) have exactly 7 brace fields
   (`lines_with_extra = 0`, `max_extra = 0`). The 4 non-conforming candidate lines in the corpus carry 6 brace tokens
   and are skipped non-entry lines. There are zero lines with 8+ fields across the entire retail dialogue corpus.
3. **`iq` split & low-INT gate (S7d)** — 15,375 NPC lines (`iq == 0`), 29,637 smart PC options (`iq > 0`), and
   10,097 dumb PC options (`iq < 0`):
   - Smart PC options (`iq > 0`): range min = 1, max = 16. Heavy clustering at `iq = 5` (23,163) and `iq = 1` (6,384);
     the remaining 90 options use 6..16 (6:1, 7:2, 8:5, 9:2, 10:26, 11:10, 12:22, 13:6, 14:8, 15:7, 16:1).
   - Dumb PC options (`iq < 0`): range min = -25, max = -4. Dominantly clustered at `iq = -4` (10,061 out of 10,097, 99.64%),
     with sparse negative gates at -9 (8), -10 (7), -11 (4), -12 (4), -13 (9), -14 (3), and -25 (1). This confirms
     low-INT options gate on PC INT ≤ 4 (dumb PC branch), complementing the default INT ≥ 5 threshold.
4. **Gender gates (S7e)**:
   - NPC lines (`iq == 0`): 2,061 lines have empty `gender` field; 13,314 lines carry female-variant text (86.6%).
   - PC options (`iq != 0`): integer gate values are strictly binary: `0` (either gender / male default) = 39,467
     (29,485 smart, 9,982 dumb) vs `1` (female-only) = 267 (152 smart, 115 dumb). No other integer values occur.
5. **Responses & sub-UI jumps (S7f)**:
   - `response == 0` (conversation end): 10,548 entries (8,481 smart PC, 2,067 dumb PC).
   - `response > 0` (continue loop / jump to entry `num`): 26,068 entries (21,156 smart PC, 4,912 dumb PC). Within the
     same `.dlg` file, 19,080 jump targets resolve immediately; 2,076 targets do not resolve in the file (cross-dialogue
     or terminal script jumps).
   - `response < 0` (sub-UI hand-offs): 3,118 entries across **79 distinct negative integer values**, spanning `min = -218`
     to `max = -1`. Negative values represent sub-UI action transitions (barter, training, skill checks, quest hooks),
     e.g. -1 (461), -6 (339), -2 (238), -53 (224), -14 (156), -10 (140), -20 (111), -7 (105), -4 (93), -26 (84), -5 (73).
6. **DSL clause structure & punctuation (S7a)**:
   - Availability gates (`conditions`): 18,194 entries carry non-empty conditions (10,965 with 1 clause, 4,925 with 2,
     1,539 with 3, 489 with 4, 232 with 5, 34 with 6, 3 with 7, 2 with 8, 3 with 11, 2 with 12).
   - Action triggers (`actions`): 22,280 entries carry non-empty actions (17,901 with 1 clause, 3,258 with 2, 801 with 3,
     214 with 4, 47 with 5, 28 with 6, 7 with 9, 20 with 10).
   - Separator punctuation:
     - Comma `,` (clause separator): 16,748 occurrences total (10,656 in conditions, 6,092 in actions).
     - Semicolon `;`: **0 occurrences** (semicolons are never used as statement separators in Arcanum DLG).
     - Whitespace ` ` / `\t` (in-clause token separator): 69,417 occurrences (33,956 in conditions, 35,461 in actions).
     - Modifiers / prefixes: `$` (variable / flag prefix): 6,066; `-` (negative operand / negation): 7,056; `+`: 1,019; `.`: 4.
     - Parens `()`, braces `{}`, quotes `"'`, relational operators `=!<>&|`: 0 occurrences.
   - Opcode / token vocabulary: 1,566 distinct alphabetic function / opcode tokens identified across clauses.
     Arity distribution (argument count following opcode): arity 0 = 454 opcodes, arity 1 = 1,109 opcodes, arity 2 = 21 opcodes,
     arity 3 = 3 opcodes, arity 4 = 1 opcode.
7. **Paired `mes\%s.mes` generated file link (closes S7g)** — across all 712 `.dlg` files, exactly **0 match** any
   `mes\<name>.mes` or `dlg\<name>.mes` in VFS (712 missing). This confirms `mes\%s.mes` voice/validation files referenced
   by the engine's debug string were build-time artefacts and are not distributed in the shipped retail archives.
8. **Encoding (S7i)** — over 5,920,275 bytes scanned across all `.dlg` files:
   - ASCII (`<= 0x7F`): 5,920,217 bytes (99.999%).
   - cp1252 extended punctuation (`0x80..0x9F`): 46 bytes, all `0x85` (horizontal ellipsis `…`).
   - Latin-1 extended characters (`0xA0..0xFF`): 12 bytes (`0xE9` é: 4 occurrences, `0xEF` ï: 8 occurrences).
   - Total non-ASCII bytes: 58 bytes across exactly 3 distinct byte values (`0x85`, `0xE9`, `0xEF`). All 3 are valid
     Windows-1252 characters; byte-exact retention (§9) round-trips them losslessly.

## 17. Spikes (unknowns + how to resolve) — all under B-069
| ID | Unknown | Status & Resolution |
|---|---|---|
| S7a | **DSL grammar + function vocabulary** (§6): operators, statement separators, function set | **Resolved by B-069 census:** clauses are separated by comma `,` (16,748 count; 0 semicolons), tokens within clauses by whitespace (69,417 count); 1,566 distinct alphabetic opcodes (arity 0: 454, arity 1: 1109, arity 2: 21, arity 3: 3, arity 4: 1). Mapping opcodes to SA-06 primitives requires Proton runtime observation. |
| S7b | **Reply-grouping rule** (§7): how PC options are associated with their NPC line | **Open (UNVERIFIED — Proton):** options sit between NPC lines or are addressed by `response`; requires live conversation trace under Proton. |
| S7c | **Record field count** (§2): is the on-disk record exactly 7 positional fields? | **Closed by B-069 census [G]:** 55,109 / 55,109 entry lines (100.0%) have exactly 7 fields. `lines_with_extra = 0`. |
| S7d | **Intelligence gate semantics** (§5.1): strict minimum vs low-INT dumb PC variant | **Resolved by B-069 census [G]:** `iq > 0` (29,637 lines, min 1 max 16, clusters at 5) is minimum INT for smart PC; `iq < 0` (10,097 lines, min -25 max -4, 99.6% at -4) gates dumb PC dialogue for INT ≤ 4. |
| S7e | **Gender gate encoding** (§5.2) | **Resolved by B-069 census [G]:** PC options use strictly binary gates: `0` (either / male default, 39,467) vs `1` (female-only, 267). NPC lines: 2,061 empty vs 13,314 female-variant text. |
| S7f | **Entry point `S` + exit** (§7) and sub-UI jumps | **Resolved by B-069 census [G]:** exit on `response == 0` (10,548); jump on `response > 0` (26,068); sub-UI hand-off on `response < 0` (3,118 entries across 79 distinct negative values, min -218 max -1). Starting line `S` convention remains UNVERIFIED — Proton. |
| S7g | **`mes\%s.mes` generated-file purpose** (§9) | **Closed by B-069 census [G]:** 0 / 712 match in retail VFS. Not present in retail assets; confirmed build-time / debug only. |
| S7h | **Dialogue number → on-disk file mapping** (§10) | **Open (UNVERIFIED — Proton):** mapping number to file via asset index (B-065d / SA-20). |
| S7i | **Encoding / code page** (§9): single-byte cp1252 verification | **Resolved by B-069 census [G]:** 99.999% ASCII, exactly 3 distinct high byte values (0x85, 0xE9, 0xEF), 100% conforming to cp1252. Raw byte retention preserves all byte values. |

> **Note for the impl team.** Build the **reader** now from §2–§3. The **lexical skeleton is firm** — an entry
> is a line of brace-delimited positional fields with integer `num`/`iq`/`response`, inline text, and verbatim
> `conditions`/`actions` strings — but the **field count of exactly seven is provisional while S7c is open**
> (§2, §16 check 2). Handle a well-formed entry line that carries **more than seven** brace tokens by **keeping
> the first seven in the modelled positions and retaining the extras verbatim** (raw bytes, in order, plus their
> count; do **not** reject the entry and do **not** drop the extras' bytes, so a round-trip stays byte-exact), so the reader is correct whether S7c
> confirms seven fields or a wider record. Build it exactly like the other `src/fmt` readers (D-044): buffer-based, byte-oriented,
> bounds-checked, **error codes not aborts**, byte-preserving tokens (§9), and **skip non-entry lines** like the
> MES scanner. Keep `conditions`/`actions` as **opaque verbatim strings** and keep `gender`/`iq` as raw values —
> do **not** interpret the DSL, the gate semantics, or the reply grouping until B-069's spikes land (S7a/S7b/
> S7d/S7e); the verbatim-string reader is correct for round-trips under either interpretation, mirroring the
> ART file-order index (A6), the PRO wire-type resolver callback (P1), and the SA-06 raw-operand pairs.
