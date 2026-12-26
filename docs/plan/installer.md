# Installer design (incl. hardware detection)

Implements R7/R8 / D-009, D-010, D-011. Extends `docs/INSTALLER.md`. Ships no game/mod data; never modifies an existing original install.

## The three questions (D-010)
| # | Question | Options | Default | Effect |
|---|---|---|---|---|
| 1 | Widescreen? | yes / no | yes | yes = 960x600 16:10 (HighRes); no = 800x600 4:3 pillarboxed. Both: internal surface → fit → linear → display (D-006). See spike S5 (C11). |
| 2 | Input mode | touch / controller / mouse+keyboard | from hw detection | sets primary input; co-active inputs per detection (below). |
| 3 | Couch co-op? | yes / no | no | yes = enable P2 join + slot UI (coop.md). |

Exactly these three prompts; nothing else asked. Everything else always installed (UAP full, all modules, 60 Hz, original timing).

## Hardware detection (question 2 default) — D-011
Uses SDL2 enumeration at install time.
| Detected | Default mode | Co-active |
|---|---|---|
| Touchscreen + game pad (handheld, e.g. Claw) | controller | touch also active |
| Game pad only | controller | — |
| Touchscreen only | touch | — |
| No pad, no touch | mouse+keyboard | — |
Detection fills the default; the user can still override at the prompt. Touch co-active on handheld matches the launcher chain (settings-inventory.md) — resolves conflict C3 (D-016+).

## Steps
1. Detect hardware (SDL2) → compute question-2 default.
2. Ask the 3 questions.
3. Locate original files: GOG installer `setup_arcanum_*.exe` via innoextract, OR existing GOG/Steam install dir, OR CD.
4. Verify: sha256 vs `manifests/` (GOG 1.0.7.4 EN). Wrong/missing → clear error, abort (B-006).
5. Fetch UAP 2.0.2: official link (terra-arcanum / ModDB) or user's copy; verify md5 5174fcb0… / sha256. Mirror only with author permission (LEGAL §5).
6. Apply UAP + HighRes 1.5 data layout **natively** (no Windows exe run; WeiDU-equivalent steps from SA-20). Force No XP Per Hit + Master Educator **off** (D-008).
7. Copy/link into data dir (copy, never modify the source install).
8. Write config: resolution per Q1, input per Q2, co-op per Q3, presentation 960/800x600 → display fit linear 60 Hz, original timing.
9. Desktop entry (Linux) / handheld launcher entry (pc.games.txt style, without touching the original install).

## Config written
`resolution={960x600|800x600}`, `input_mode={touch|controller|mkb}`, `input_coactive=[...]`, `coop={on|off}`,
`present=fit,linear,60`, `timing=original`, `mods=uap202+highres15`, `xp_per_hit=off`, `master_educator=off`, `data_dir=<path>`,
`renderer=gles2` (SDL2 GLES2 driver, software composite → 1 scaled quad; D-032), `art_cache_mb=<budget>` (LRU, D-034).

## VIM1S / resource target (R11)
The build ships one small ARM64 ELF (dep allow-list D-033, binary-size gate B-047); the installer adds no heavy runtime.
`renderer=gles2` is the default on the VIM1S/ARM GLES class; the perf budget (perf-budget.md) is a release gate, not an install option.

## Legal / safety
- No game or mod files in the repo or the installer binary (LEGAL §6, check-clean).
- UAP mirror only with written permission; outreach drafts never auto-sent (LEGAL §5, R8).
- Data dir separate from any original install; original install read-only reference (D-014).

## Acceptance (R7/R8, B-005/B-006)
Fresh-VM install from GOG installer and from an install dir both succeed; each question changes only its own setting;
wrong/missing hash → clear error; `tools/check-clean.sh` green (ships nothing).

## Non-interactive / paths (D-027)
- Source copy auto-detected (GOG, Steam, Proton/Heroic prefixes, `~/Games/GOG/Arcanum`). If not found, the installer asks for a path. That is a required input, not a 4th choice.
- Flags pre-answer the questions without adding new ones: `--source <dir>`, `--data-dir <dir>`, `--answers widescreen=y,input=controller,coop=n`, `--yes` (accept the hardware-detected defaults).
- widescreen=no ships only after spike S5 (B-032) passes. Fallback: the original 800x600 UI layout (the native resolution of the base game), pillarboxed.
