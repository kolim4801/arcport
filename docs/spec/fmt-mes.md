# SA-03 · MES: message / text-table (`.mes`) format

Facts-only spec (LEGAL §3) for B-009. Impl builds the parser from this doc + the permissive sources.

**Sources & method**
- **ArcNET** (MIT, `Bia10/ArcNET`, commit `baa7cb5` / `LICENSE` = MIT, pinned & re-verified via GitHub API
  2026-10-30): `MessageFormat.cs` (parser + writer). Impl may copy this MIT code (D-004).
- **Observation of the user's binary** (facts): `Arcanum.exe` string table — `Can't load message file [%s].`,
  `Line %d in [%s] exceeds the maximum line length for message files.`, `Checking generated dialog file
  mes\%s.mes`, `Missing entry %d in rules\reaction_colors.mes`, `Read line schematic.mes line %d: %d %d %d`,
  and the full `Rules\*.mes` / `oemes\*.mes` / `WorldMap\WorldMap.mes` path list (FINDINGS §4). FINDINGS §3
  `tig_str` = "parser: flag lists, complex values".
- **Real-install evidence:** B-054 ran `arcport-fmt census all` on the user's Mac with the PR #29
  build. Aggregate output stays outside git at `/workspace/arcanum-spike/b054-all.txt` on the box;
  §12 folds back counts/histograms only (D-056). No text bytes were read here. The census tests the
  reader's grammar coverage; engine line-cap, duplicate lookup and rendering behaviour remain open.
- MES is a **text** format; "endianness" does not apply. Line scanning is byte-oriented (see §5 encoding).

## 1. What a `.mes` file is
A line-based text table mapping an **integer key** to one or two **brace-delimited** string tokens. It backs
almost everything textual: UI strings, rules tables (`Rules\*.mes`), name tables (`oemes\oname.mes`,
`faction.mes`), world-map text, and the per-dialog check files (`mes\%s.mes`). The exe references `.mes`
134 times (FINDINGS §4) — it is the single most common data format in the game.

## 2. Line grammar (MessageFormat.cs)
Each **entry** is one line of the form:
```
{<index>}{<text>}                 ← 2 tokens
{<index>}{<sound>}{<text>}        ← 3 tokens (optional sound-id field)
```
- A token is the text between a `{` and its matching `}`.
- The **first** token is the integer `index` (entry key).
- If the line has **exactly two** tokens → `(index, text)`, no sound.
- If the line has **three** tokens → `(index, sound, text)`; `text` is always the **last** token, `sound`
  the middle one.
- Entries are stored/returned in **file order**; the ordered entry list is the lossless source of truth.
  Lookup is by `index` via a **secondary** index built over that list (do not discard order or duplicates,
  §4; duplicate-winner choice stays open until **spike M2**).

## 3. Line classification (parse rules)
Scanning each line (ArcNET `ParseText` / `ParseLine`):
1. Skip the line if it is empty or whitespace-only.
2. Skip the line if its **first non-trivial character is not `{`**. This cleanly drops `//` comment lines,
   section banners, and any prose between entries — they simply don't start with `{`.
3. Tokenise the brace-delimited tokens. If the first token does **not** parse as an integer → skip the line.
4. Read token 2; if a token 3 exists, it is `text` and token 2 is `sound`, else token 2 is `text`.

A file is therefore **robust to comments and blank lines**: only well-formed `{int}{…}` lines become entries.

## 4. Edge cases & engine-side constraints

| Case | Behaviour / rule | Source |
|---|---|---|
| Comment lines (`// …`) | Not special-cased; dropped by rule §3.2 (don't start with `{`) | ArcNET |
| Blank / whitespace lines | Dropped (§3.1) | ArcNET |
| Max line length | The exe has an overlong-line diagnostic; exact cap and runtime handling unknown → **M1**. B-054 maximum is 1965 B; `line_cap_unknown=1` (§12). | exe string + census |
| Duplicate index | Keep all in file order; B-054 finds 1 file with 1 duplicated index. Engine lookup winner remains **M2**. | ArcNET + census |
| Missing expected entry | The exe contains `Missing entry %d in rules\reaction_colors.mes`; whether the engine continues, degrades, or hard-crashes afterward is **unverified** | exe string; runtime behaviour unverified |
| Load failure | The exe contains `Can't load message file [%s]` (and strings associating AntiTeleport / random encounters with a "bad message file"); whether a subsystem disables itself, degrades, or the failure is fatal is **unverified** | exe string; runtime behaviour unverified |
| Newlines inside `text` | A displayed string may contain escape/markup; whether a literal newline can appear mid-entry (line continuation) is **spike M3** — ArcNET treats one physical line = one entry | ArcNET |
| `{index}` only, no text token | Fewer than 2 tokens → not an entry (skipped) | ArcNET |

## 5. Encoding (parse carefully)
- ArcNET decodes bytes as **UTF-8**. The original 1.0.7.4 data predates UTF-8 practice and is almost
  certainly **single-byte (Windows-1252 / the game's code page)**. For EN data the two agree for ASCII;
  non-ASCII glyphs (accents, special punctuation) differ. The impl should decode as the game's code page,
  **not** assume UTF-8. Exact code page = **spike M4** (confirm against Ziji's files, aggregate only). Because
  the code page is unresolved, **do not promise a byte-exact round-trip from decoded strings alone**: either
  retain the **original token bytes** alongside the decoded string (the lossless representation), or defer the
  byte-exact guarantee until M4 is confirmed. This matters for correct on-screen text and for lossless
  re-serialisation of non-ASCII / unmappable bytes.
- The brace/token scan is byte-safe either way: `{`, `}`, and ASCII digits are single bytes in both.

## 6. `tig_str` "flag lists / complex values" (consumer layer, not the MES grammar)
FINDINGS §3 records `tig_str` as a parser for "flag lists" and "complex values". This is **above** the MES
line grammar: the MES value (the `text` token) is itself re-parsed by the consuming subsystem into structured
data. Observed shapes (exe):
- **Space-separated integer tuples** inside one `text` token, e.g. `Read line schematic.mes line %d: %d %d %d`
  (three ints per entry) — schematics encode ingredient/result as a numeric tuple in the message text.
- **Rules tables** (`Rules\magictech.mes`, `spelllist.mes`, `xp_critter.mes`, `WMap_Rnd.mes`,
  `InvenSource.mes`, `AutoEquip.mes`, `AntiTeleport.mes`, `BroadCastRules.mes`, `Lighting Schemes.mes`,
  `*EyeCandy.mes`) use the MES line grammar as a container; each `text` token is a flag list / tuple / token
  string defined per-table.
B-009's MES decoder only needs to deliver the raw `(index, [sound], text)` triples **faithfully**; the
per-table interpretation of `text` belongs to the subsystem specs (SA-09 magick-tech, SA-14 quests,
SA-15 inventory, SA-18 worldmap) and to spike S1 (script VM). The exact per-table tuple grammars are
out of scope here (noted as **spike M5**, resolved by those SAs).

## 7. UAP / HighRes differences
- MES **grammar is unchanged** by UAP/HighRes. UAP ships **many additional** `Rules\*.mes` and expands
  existing tables (more spells/tech, race mod entries, extra modules); format identical, only entries added.
- Because lookup is by integer index, UAP relies on added indices and (per spike M2) likely override of
  existing indices via the VFS overlay (later archive wins, SA-01). Whether UAP overrides a whole `.mes`
  file or merges entries is governed by the VFS layer (SA-01 spikes V1–V3), not the MES parser.

## 8. VIM1S lean impl notes
- `.mes` files are small text; parse **once** on first use into an **ordered entry list** (the lossless source
  of truth, §2) and build a **secondary `index →` lookup index** over it for `O(1)`/binary-search access —
  without discarding file order or duplicate indices (§4, spike M2). `Rules\*.mes` are read at startup and
  kept resident (tiny).
- Avoid re-reading per lookup. Retain each entry's **original token bytes** (or defer the byte-exact guarantee
  to M4, §5) so non-ASCII / unmappable text round-trips losslessly; the decoded string is derived from them.
- Decode strings lazily only if a table is huge, but in practice total MES memory is negligible against the
  256 MB budget; the LRU art cache (D-034) is the real consumer, not MES.

## 9. Implementer acceptance tests (synthetic fixtures — no game data)
Author these as small text blobs; all content invented.

**T-MES-1 — two- and three-token entries + noise.**
```
// a comment line — must be ignored
{1}{Hello}
   {2}{Greetings}
{3}{fanfare_01}{The king approaches.}

this line has no braces and must be ignored
{4}{}
```
Expect: entries `1→(sound=null,"Hello")`, `2→(null,"Greetings")`,
`3→(sound="fanfare_01","The king approaches.")`. Entry `4` has an **empty** text token → still an entry
`(null,"")` (two tokens present). The comment, the blank line, and the brace-less line are dropped.

**T-MES-2 — non-integer first token is skipped.**
```
{note}{not an entry}
{10}{kept}
```
Expect: only `10→"kept"`; the `{note}…` line is skipped (first token not an int).

**T-MES-3 — tuple value passthrough.**
`{700}{3 1 2}` → entry `700` with `text == "3 1 2"`. Assert the decoder returns the raw string unchanged
(the `tig_str` tuple split is a separate layer, §6).

**T-MES-4 — lossless round-trip (incl. non-ASCII / unmappable bytes).**
Parse T-MES-1's valid entries, re-serialize with `{index}{text}` / `{index}{sound}{text}`, parse again;
assert the entry set is identical (order preserved). Additionally include an entry whose `text` token holds
**non-ASCII bytes** (e.g. a `0xE9` and a byte that the chosen code page cannot map, invented — not game text)
and assert the re-serialised bytes are **byte-identical** to the input. This proves the implementation retains
original token bytes (or has pinned M4) rather than lossily decoding; a decoded-string-only pipeline fails
this case.

## 10. Aggregate checks to run on the user's Mac data (B-053)
Run on the Mac where the DATs live (`~/arcanum-native-port-data/`) with a throwaway `/tmp` script kept
**outside the repo**; emit **only** the aggregates below — never `.mes` text or lines into git (quoting game
text would breach LEGAL §3). Each check validates a claim above.
1. **File / entry counts** — number of `.mes` files across all archives + loose; per-file entry-count
   histogram; total entries. This is a **separately measured** file count; do **not** compare it to the
   `.mes 134` figure, which counts `.mes` *references in the executable* (FINDINGS §4), a different quantity.
   Count **overlong lines separately** (they feed **M1**, §10 check 4) from other diagnostics; the generic
   parse-error count is **expected 0 only once the M1 line cap is known** — until then an overlong line may be
   reported as an error without contradicting the §3 rules. Report any *other* parse error (**expect 0** with
   the §3 robust rules).
2. **Dropped-line ratio** — per file, count lines dropped by §3 (blank/whitespace, not-starting-`{`,
   non-integer first token) vs lines accepted as entries. Confirms comments/banners are silently skipped.
3. **Token-count distribution** — count 2-token `(index,text)` vs 3-token `(index,sound,text)` entries
   (how common the sound field is); confirms §2. Report any entry with >3 or <2 tokens (**expect 0**).
4. **Max line length** (feeds **M1**) — longest line in bytes across all `.mes`; brackets the engine's cap.
5. **Non-ASCII byte distribution** (candidate evidence for **M4**) — count of bytes `≥ 0x80` per file and the
   distinct high-byte set (counts only, no surrounding text). All-ASCII ⇒ code page is moot for EN data; a
   clustered high-byte set *may guide* code-page investigation but does **not** by itself identify the
   character mapping. Use these aggregates as candidate evidence; M4 is **resolved through the Proton render
   comparison in §11**, not by byte counts. Never emit the bytes in context.
6. **Duplicate indices** (feeds **M2**) — per file, count indices that appear more than once; report the
   count only (which of first/last-wins still needs the Proton observation in M2).

## 11. Spikes

| ID | Unknown | Method |
|---|---|---|
| M1 | Maximum line length the engine enforces | Input measured (§12.1): max line length bucket is 1792 (2 lines in 1792..2047 B), 24 lines > 1024 B, 0 lines > 2048 B. On-disk input length bounded <2048. Engine runtime cap enforcement and error behavior remain **OPEN** (needs Proton observation with crafted overlong lines) |
| M2 | Duplicate-index resolution (first- vs last-wins) and whole-file-vs-merge override | Input measured (§12.1): exactly 1 duplicate key in 1 file across the install. Lookup winner (first- vs last-wins) and overlay merge resolution remain **OPEN** (needs Proton observation) |
| M3 | Can a `text` token span a physical newline (line continuation)? | Input measured (§12.1): multiline entries do exist on disk (759 entries spanning newlines across 12 files; 1519 unbalanced-brace lines across 13 files). Engine line continuation and parser recovery behavior remain **OPEN** (needs Proton observation) |
| M4 | Exact code page of the original text; byte-exact handling | Candidate input measured: 816 high bytes across 11 files (5 distinct values). Exact code page and character mapping remain **OPEN** (needs Proton observation / render comparison) |
| M5 | Per-table `text` grammars (magictech/spelllist/schematic/WMap_Rnd/…) | Deferred to SA-09/14/15/18 + spike S1; MES decoder stays table-agnostic |

> **TODO (spec team) — raised by the B-009/D-044 impl (`src/fmt/mes.c`).** The reader takes the conservative reading where the spec is open; please confirm/close against the running oracle (B-053):
> - **M1 (line cap):** the reader does **not** impose any maximum line length (rejecting long lines could drop valid data). Confirm the engine's cap so we can optionally warn/match it.
> - **M2 (duplicates):** `arc_mes_lookup` returns the **first** entry in file order for a duplicated index; all duplicates are retained and iterable. Confirm whether the engine is first- or last-wins so the lookup default can match it.
> - **M3 / token scan:** tokens are scanned non-nesting (one physical line = one entry; a token ends at the next `}`). A `text` token containing a literal `}` or spanning a newline is therefore **not** supported. Confirm no real `.mes` text does either (if it can, M3 needs a resolution before the reader changes).

## 12. Byte-truth (B-054, real install)

Evidence: Mac, PR #29 build, `arcport-fmt census all`, retained outside git in the box's
`/workspace/arcanum-spike/b054-all.txt` (D-056). Scope: **238 resolved MES files**, **53683 entries**,
**0 non-M1 errors**, **`line_cap_unknown=1`**. No all-layers or original-engine runtime result is claimed.
The 238 file count is independent of the 134 executable references (§1/§10 check 1).

| Check | Aggregate observation | Confirmation / contradiction / limit |
|---|---|---|
| 1, counts/errors | 238 files; 53683 entries; per-file entries 0–4144, mean 225.559; 2 files with 0 entries; 0 non-M1 errors | Consistent with §2/§3 grammar coverage by this reader. Does not validate behaviour under the original engine's unknown cap. |
| 2, classification | accepted=53683, dropped=17577 (24.666% of 71260 classified lines); per-file dropped 0–2061, mean 73.853 | Consistent with §3 skipping non-entry lines; no breakdown proving every skip reason or that no malformed/multiline entry was silently dropped. |
| 3, tokens | 2:53683; no 3-token entries or other token counts among accepted entries | Confirms the two-token form in §2. The optional sound/three-token form is unexercised, not contradicted. |
| 4, line lengths | maximum 1965 B; per-file maxima 8–1965 B, mean 126.903 B | Measures input sizes only. Does not establish the engine cap or its recovery policy (M1); the reader imposes no cap. |
| 5, high bytes | 816 high-byte occurrences across 11 files; 227 files have 0; per-file range 0–168, mean 3.429 | Contradicts an all-ASCII assumption; confirms §5 needs byte-preserving handling. Does not identify the code page (M4). |
| 6, duplicates | 237 files with 0 duplicated indices; 1 file with 1 duplicated index | Confirms duplicates occur and must be retained (§2/§4/§8). Neither first-wins nor last-wins is established (M2). |

High-byte histograms (byte labels only, no text/context): **129:1, 146:474, 151:1, 167:336, 233:4**
(**5 distinct** byte labels, **816 occurrences**). Counts per file: **0:227, 2:1, 3:2, 6:2, 115:4, 168:2**.
Distinct high-byte counts per file: **0:227, 1:9, 2:2**. These distributions are candidate evidence for
M4, not a character mapping; do not infer Windows-1252 or UTF-8 validity from them alone.

The remaining rules have the following evidence limits:

- **§2/§4/§8 ordering and lookup:** counts do not test file-order preservation or lookup performance.
  Retain the ordered list and all duplicates; the current first-wins lookup stays provisional (M2).
- **§3/§4 edge cases:** aggregate parsing does not separately exercise empty text tokens, integer-key
  rejection, brace escaping/nesting or physical-line continuation. M3 remains open despite 0 non-M1 errors.
  Comment/blank skip policy is consistent with the dropped count, not an observation of engine recovery.
- **§4 diagnostics:** missing-entry and load-failure behaviour is untested. The overlong-line diagnostic
  remains evidence of a diagnostic, not proof of an observed runtime limit or error response.
- **§5/§8 losslessness:** retain original token bytes while M4 is open. The high-byte histogram supports
  that requirement but does not itself verify byte-exact re-serialisation or correct glyph rendering.
- **§6 consumer grammars:** tuple/flag-list interpretation (M5) is untested; this census only classifies
  MES entries. It does not establish any table's meaning.
- **§7 UAP/HighRes:** one resolved installed-set run is compatible with the common grammar; it does not
  prove cross-version invariance, entry additions, whole-file replacement or entry merging (SA-01/M2).
- **§8 memory policy / §9 synthetic cases:** file/entry sizes guide budgeting but do not measure parsed
  memory or validate every synthetic branch; the three-token case remains needed as synthetic coverage.

No measured MES grammar rule needs reversing. **B-068 probe aggregates** are folded into §12.1 below.
M1 runtime cap enforcement, M2 duplicate lookup winner, M3 engine continuation semantics, and M4
code page render comparison remain **OPEN** (all need Proton observation).

### 12.1 B-068 probe results (real install, Mac census probe) — MES probe aggregates

Evidence: Mac reference install `arcport-fmt census probe` run 2026-10-31 at main `026f847`; aggregate output retained outside git in `/workspace/arcanum-spike/b068/probe.txt` (counts/histograms only, no text or filenames copied here). Scope: **238 resolved MES files**, **71260 classified lines**, **53683 accepted entries**.

| Probe check | Aggregate observation | Consequence for the spec |
|---|---|---|
| Line length cap (M1) | `lines_over_1024=24, lines_over_2048=0`; `line_lengths_256` (`n=71260, min=0, max=1792, mean=4.088, distinct=7`): `0:70451, 256:588, 512:149, 768:48, 1024:16, 1280:6, 1792:2` | All 71260 lines across the installed set are strictly under 2048 bytes (0 lines > 2048). 24 lines exceed 1024 B; the max bucket is 1792 (2 lines between 1792 and 2047 B). Input bounds are established; original engine cap enforcement and diagnostic triggering remain UNVERIFIED pending Proton observation. |
| Duplicates (M2) | `files_with_duplicates=1, total_duplicate_entries=1, duplicate_keys=1`; `duplicates_per_file`: `0:237, 1:1` (`n=238, min=0, max=1, mean=0.004, distinct=2`) | Confirms duplicates are an isolated edge case (exactly 1 duplicate key in 1 file across the corpus). Lookup winner (first- vs last-wins) remains UNVERIFIED pending Proton observation. |
| Multiline entries (M3) | `entries_spanning_newlines=759, files_with_multiline_entries=12, multiline_tokens=759` | Multiline entries exist on disk: 759 entries span physical newlines across 12 files. |
| Unbalanced braces (M3) | `unbalanced_braces`: `total=1519, lines=1519, files_with_unbalanced=13` | 1519 lines across 13 files contain unbalanced braces. Engine tolerance and line-continuation parsing remain UNVERIFIED pending Proton observation. |
| Code page (M4) | High-byte occurrences (816 across 11 files, 5 distinct byte values from B-054) | Code page character mapping stays **OPEN** (needs Proton observation / render comparison). |

**Spike resolution status (M1, M2, M3, M4):**
- **M1 (Line length cap):** On-disk line lengths are bounded under 2048 bytes (max bucket 1792, 24 lines > 1024 B, 0 lines > 2048 B). Structural input bounds are closed. Engine runtime enforcement of the cap remains **OPEN** (needs Proton observation with crafted overlong lines).
- **M2 (Duplicates):** Duplicate key count is settled as 1 duplicate key in 1 file. Engine lookup winner (first- vs last-wins) and VFS overlay resolution remain **OPEN** (needs Proton observation).
- **M3 (Multiline & unbalanced braces):** Measured that 759 entries span newlines across 12 files and 1519 lines have unbalanced braces across 13 files. Whether the original engine parses across newlines or skips/errors remains **OPEN** (needs Proton observation).
- **M4 (Code page):** Code page mapping stays **OPEN** (needs Proton render comparison).
