# Project plan (Opus v1)

Clean-room native Linux (x86_64 + aarch64) engine for Arcanum 1.0.7.4 EN + UAP 2.0.2 + HighRes 1.5,
exact parity with Ziji's MSI Claw handheld, plus 1-2 player couch co-op, **running inside a strict resource
budget on a Khadas VIM1S (R11)**. Scope = requirements R1-R11 (owner Ziji).
Detail docs: `docs/plan/phases.md`, `parity.md`, `spec-areas.md`, `coop.md`, `installer.md`, `conflicts.md`, `perf-budget.md`.

## 1. Goals
- G1 One native ELF per arch runs the user's own data unmodified; no Wine, no shipped game/mod files.
- G2 Looks and feels identical to the handheld: 960x600x32 internal → fit/linear to display, 60 Hz, original timing.
- G3 All handheld mods always on (UAP 2.0.2 full, HighRes 1.5); No XP Per Hit + Master Educator off.
- G4 Installer asks exactly 3 things; everything else automatic.
- G5 Couch co-op per D-012 rules.
- G6 Clean-room + legally shippable (LEGAL §8) before any public release.
- G7 Resource-saving: runs inside the perf budget (`perf-budget.md`) on a Khadas VIM1S (ARM64 A35 / Mali-G31), GLES2 renderer, small binary, light deps; co-op in the same budget.

## 2. Acceptance table (one row per requirement)
| R | Requirement | How verified |
|---|---|---|
| R1 | Native ELF x86_64 + aarch64, C11+SDL2, GPL-3.0, clean-room | CI builds both arches; `tools/check-clean.sh` green on full history; LEGAL §3 role recorded per PR |
| R2 | Render 960x600x32 → fit/linear to display (1920x1200 Claw), 60 Hz | Pixel-diff static scene vs Proton capture ≤ tolerance (parity.md); internal res + filter asserted in code + test B-002 |
| R3 | Timing/FPS parity (clock, scroll 60/30, anim, RT+TB speeds) | Timing harness delta per metric within tolerance vs Proton capture (parity.md, B-003); fixed-ms clock unit test B-008 |
| R4 | Mods always on (UAP full + HighRes), XP-per-hit + Educator off | New game as Orc (Race Mod) starts; module list loads; config forces the two off; B-010 |
| R5 | All common pads + touch + m+kb, hw detection, arcanum-claw default | Layout table from settings-inventory reproduced in test; gestures behave as listed; B-007 |
| R6 | Couch co-op 1-2P rules (clamp, break, P1 story, slot assign) | COUCH-COOP-PLAN acceptance; unit + scripted tests; B-011 |
| R7 | Installer asks exactly 3 questions | VM test: each question changes only its setting, no other prompt; B-005 |
| R8 | Original files from user, hash-checked; ship none | Wrong/missing file → clear error; sha256 vs manifests; check-clean green; B-006 |
| R9 | REA facts feed spec; no decompiler output/binaries in git | FINDINGS §5 complete (B-020); grep clean; facts-only docs |
| R10 | PR-only main, independent review (Gemini-only since D-084: other Gemini model or fresh agy session), CI both arches + local/Lima fallback | Branch protection; review in PR; CI green or Lima smoke (D-013); B-022 |
| R11 | Runs inside the perf budget on a Khadas VIM1S (ARM64 A35, ~2 GB RAM, Mali-G31), GLES2 renderer, small binary, light deps, co-op in budget | `--stats` (frame ms, CPU time, peak RSS, art-cache, tex-uploads) meets `perf-budget.md` on the capped arm64 proxy + A35 throttle estimate; final sign-off on the real device; dep allow-list (D-033) enforced; binary-size gate (B-047); per-milestone perf gates (§3); B-042..B-048 |

## 3. Phases + critical path
Perf gate column = R11 budget checked with `--stats` on the capped arm64 proxy (perf-budget.md) at each milestone from M2.
| M | Goal | Gate | Perf gate (R11) |
|---|---|---|---|
| M0 | Scaffold, docs, inventory, CI, this plan | plan reviewed, PR merged | — (budget defined: perf-budget.md; `--stats` harness B-042 lands in M2) |
| M1 | Data layer: VFS (DAT+PATCHn+loose+modules), MES/ART/PRO decode | resolves every user file; hashes match | lazy reads + mmap, no full preload; peak RSS of a full VFS scan ≤ target (D-034, B-043) |
| M2 | Renderer + map viewer 960x600 → fit/linear; input layer | render parity (B-002); input layout | `--stats` harness (B-042); GLES2 backend = 1 upload + 1 quad/frame (D-032, driver SPIKE B-045); map scroll ≤1 core avg, frame < 16.6 ms, RSS ≤256 MB |
| M3 | Objects, movement, LOS/visibility, TimeEvent at original timing | timing parity (B-003) | walk/scroll a populated map inside CPU + RSS budget; art LRU evicts, no leak (B-043 map-load gate) |
| M4 | Script VM + dialogue + quests | Shrouded Hills scripted run | scripted run stays in budget; no per-tick alloc spikes |
| M5 | Combat RT/TB, AI, magick/tech, inventory, barter | combat replay parity | combat replay inside CPU budget on A35 estimate |
| M6 | Saves, world map, movies, music | save round-trip; playthrough smoke | music (minimp3) light; Bink path within budget or skippable (D-033/B-035); RSS holds |
| M7 | Couch co-op | COUCH-COOP-PLAN acceptance | co-op overhead ≤5% CPU / ≤16 MB / GPU unchanged (D-035, B-046) |
| M8 | Installer (3 questions) + handheld launcher entry | fresh-VM install from GOG installer | binary-size gate ≤ target, dep allow-list enforced (B-047); startup ≤5 s |
| M9 | Legal clean-up, neutral name, public | LEGAL §8 ticked | full budget met on the **real VIM1S** device (final R11 sign-off) |

**Critical path:** M1 VFS → M1 decoders → M2 renderer(parity) → M3 objects/timing(parity) → M4 scripts/dialogue
→ M5 combat → M6 saves → M7 co-op → M8 installer → M9 public.
Parallelizable off path: spec docs (continuous), parity harness tooling (M1-M2), installer skeleton (from M1), Lima/CI (M0-M1).
Hard dependency: M3 timing + M4 scripts both need M1 formats; M6 saves needs M4/M5 object+combat state; M7 needs M3 movement/LOS + M5 turns.

## 4. Risks + spikes
| ID | Risk | Mitigation / spike |
|---|---|---|
| K1 | Script VM + dialogue semantics unknown depth | Spike S1: decode one `.scr`/`.dlg`, map opcodes from observation + MIT docs; black-box oracle for behaviour |
| K2 | Timing parity hard to match frame-for-frame | Spike S2: capture harness first (parity.md); fixed-ms clock; tolerances agreed before coding |
| K3 | Save format (TFAF/TFAI/GSI) needed for story parity | Spike S3: round-trip a known save vs oracle; versioned |
| K4 | UAP 234 patch runs = behaviour we must re-derive | B-020 maps runs→function names→words in `docs/spec/uap-behaviour.md`; no code copied |
| K5 | Bink movie decoder licence (FFmpeg GPL vs ours) | Spike S4 / B-012: prefer own decoder or GPL-compatible path; movies non-blocking |
| K6 | HighRes data assumes 960x600; 800x600 (widescreen=no) may mismatch | Spike S5: does UAP/HighRes data layout require widescreen? (conflicts C11) |
| K7 | Proton capture on Lima x86 VM ≠ handheld exactly | Handheld = final parity authority; VM = routine (parity.md) |
| K8 | CI billing block (sister project) | Local CI + Lima authoritative (D-013); Actions best-effort |
| K9 | Clean-room contamination via decompiler output | Role-per-session (LEGAL §3); impl reads `docs/` only; grep gate |
| K10 | arm64 has no Proton, so no direct oracle | D-026 transitive bit-identical trace; spike S6 box64/FEX (B-039) |
| K11 | VIM1S perf budget (R11): A35 CPU / 2 GB RAM / Mali-G31 may be too tight; GPU driver unknown | perf-budget.md gates from M2; `--stats` on capped arm64 proxy + A35 throttle estimate, real device final; GLES driver SPIKE B-045; LRU art cache (D-034) |

## 5. Test strategy
- **Unit**: geometry (fit rect, scale), fixed-ms clock, VFS order, format decoders; run without user data (data-driven tests skip when absent).
- **Parity harness** (parity.md): render (pixel-diff static scenes) + timing (frame times, scroll px/s, anim cadence, RT/TB action timing) vs Proton capture; tolerances documented.
- **Scenario**: scripted playthrough slices (Shrouded Hills, combat replay, save round-trip).
- **Co-op**: clamp (P2 cannot path outside P1 visibility), both break keys, P2 ignored in story UI, slot persist.
- **Install**: fresh-VM from GOG installer (innoextract) + from install dir; wrong-hash error path.
- Oracle = **original under Proton** for parity (not arcanum-ce, to avoid contamination); arcanum-ce only as spec-team behaviour sanity check (D-003).

## 6. Agent work protocol
- Read order per session: AI-WORK-RULES → HANDOVER → LEGAL → DECISIONS → relevant plan docs.
- One clean-room role per bot session, recorded in PR (LEGAL §3). Spec team writes `docs/re` + `docs/spec`; impl team writes `src/`, reads `docs/` + permissive format docs only.
- main only via PR; independent review — Gemini-only since 2026-10-31 (D-084: other Gemini model or fresh agy session, bot if all limited); never force-push (D-015).
- Decisions appended to DECISIONS.md (append-only); work items to BACKLOG.md; state to HANDOVER.md.
- No game/mod files, exe/dll, or decompiler output in git (check-clean). No outreach sent by bots. No real-money spend.
- Unknowns about binary/formats are marked as spikes, never invented.

## 7. Installer summary (detail: installer.md)
3 questions: widescreen y/n · input mode touch/controller/m+kb (default from hw detection) · couch co-op y/n.
Everything else automatic: locate+verify user's original files (sha256 vs manifests), fetch+verify UAP 2.0.2, apply UAP/HighRes
data layout natively (no Windows exe run), write config (960x600→display, fit, linear, 60 Hz, original timing), desktop/handheld entry.
Ships no game or mod data; never modifies an existing original install (copy, never in place).

## 8. Facts appendix pointer
All binary/format/timing facts live in `docs/re/FINDINGS.md` (REA, facts only) and the spec docs listed in `docs/plan/spec-areas.md`.
Conflicts + resolutions: `docs/plan/conflicts.md` → decisions D-016+ in `docs/DECISIONS.md`. Measured parity target: `docs/settings-inventory.md`.
