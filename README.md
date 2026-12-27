# arcanum-port (Clean-Room Native Engine)

> Unofficial fan project. Not affiliated with or endorsed by Troika Games, Sierra, Activision or GOG.
> Contains **no game data**. You need your own copy of *Arcanum: Of Steamworks and Magick Obscura* (GOG, Steam or CD, v1.0.7.4 English).

Goal: a native Linux (x86_64 + aarch64) clean-room engine that runs the original Arcanum data with
UAP 2.0.2 + High Resolution Patch 1.5, plays like the handheld setup
(960x600 rendered → 1920x1200, fit, linear, 60 Hz, original timing), and adds 1-2 player couch co-op.

Status: **`v2.1.9` Stable released** — Parity maintenance release building on `v2.1.0` (optimal transactional AutoEquip with `Rules/AutoEquip.mes` parser, per-item v4 durability persistence, signed STR encumbrance tiers with restored item weight fallback and pre-transfer seeding, script VM fail-closed loop/goto and `SAP_DIALOG` skip-default/live-mob dispatch, GUID-matched `mobile.md`/`mobile.mdy` two-pass restore with `dialog_script_id` extraction, tag-partitioned O(N+M) verbatim opaque archive preservation and `MOBX` overlay, and Bink splash multi-movie sequencing/final-frame presentation/decode-failure fallback).


- Optional runtime `ffmpeg` pipe player for Bink video/audio uses `pipe`/`fork`/`execvp`, with no FFmpeg linkage and a clean-room `arc_bik` fallback.
- `arc_fow` provides per-tile exploration shroud on CPU and GPU renderers.
- `arc_weather` provides rain with roof suppression, surface-specific `ARC_SFX_FOOTSTEP` sounds, and a looping ambient bed.
- SCR VM supports `LoopFor`, `LoopEnd`, `LoopBreak`, and `SFO_CURRENT_LOOPED_OBJECT`; dialogue DSL covers `wp`, `iq`, `bl`, `cu`, `te`, `ti`, `sp`, and `mv`.
- Carry-weight, barter, combat, and worldmap curve helpers model Arcanum rules, alongside effects for 16 spell colleges.
- Save loading extracts `mobile.md` static diffs read-only; maps support Type-11 facades and `terrain.tdf * 64` fallback dimensions.

| Doc | What |
|---|---|
| docs/MASTER-PLAN.md, docs/PLAN.md, docs/plan/ | Goals, phases, detailed plan |
| docs/ARCHITECTURE.md | Engine layout |
| docs/FEASIBILITY.md | Options, existing projects, verdict |
| docs/COUCH-COOP-PLAN.md | Co-op rules and design |
| docs/INSTALLER.md | Installer: 3 choices, user supplies original files |
| docs/MODS.md | Mods installed by default |
| docs/settings-inventory.md | Measured handheld setup (parity target) |
| LEGAL.md | Clean-room rules, what may ship |

Build: `cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build` (C11, SDL2 optional).
Local CI: `tools/ci-local.sh`. Licence: code GPL-3.0-or-later (`LICENSE`), docs CC BY 4.0 (`LICENSE-docs`).

## Usage

- `arcport --art-demo` / `arcport --map-demo`: synthetic cache and scene demos.
- `arcport --data <install_dir> [--map-index N] [--center tx,ty] [--no-objects]`: load and render map from VFS data directory (`--no-objects` disables object layer; `--map-index` defaults to 0; `--center` defaults to map center).
- `arcport --data <install_dir> --screenshot-internal out.png`: headless frame snapshot to PNG.
- `arcport --data <install_dir> --input-script script.txt [--map-index N] [--frames N] [--screenshot-internal out.png] [--stats]`: headless deterministic input replay on a fixed 16 ms logic clock.
- `arcport --data <install_dir> --game --window [--coop]`: full interactive front-end and campaign mode (`--start-state` selects initial screen).
- `arcport --play-bik <movie.bik> [--frames N] [--screenshot-internal out.png]`: play through an optional runtime `ffmpeg` process, or use the clean-room `BIKf..BIKi` demux and frame-preview fallback.
- `sh tools/make-release.sh --version 2.1.9 --arch <x86_64|aarch64>`: build deterministic `.tar.gz`, self-extracting `.run` GUI setup wizard, and standalone online wizard.

### Input script replay format

The `--input-script FILE` flag reads a text event stream, with lines formatted as `t_ms kind args...` (comments start with `#`, empty lines ignored):
- `key_down <name>` / `key_up <name>`: key press/release (e.g. `w`, `a`, `s`, `d`, `up`, `down`, `left`, `right`).
- `mouse_move <x> <y>`: mouse motion in render coordinates.
- `mouse_down <button> <x> <y>` / `mouse_up <button> <x> <y>`: mouse button down/up (`left`, `right`, `middle` or `0`, `1`, `2`).
- `finger_down <id> <x> <y>` / `finger_move <id> <x> <y>` / `finger_up <id> <x> <y>`: touch finger event.
- `pad_button <player> <button> <0|1>`: gamepad button (`0` or `1` for player; buttons `a`, `b`, `x`, `y`, `dpad_up`, etc.).
- `pad_axis <player> <axis> <value>`: gamepad axis (`lx`, `ly`, `rx`, `ry`; value range -32768..32767).



## What's New in v2.1.0 Stable

20-round Local Couch Co-op campaign: D-039 hotplug & live drop-in/drop-out (respecting `--no-coop`), walled-in join snap & bounded combat/KO-guarded regroup, manual P2 melee/ranged combat & ground loot assist (`SA-19`), unified revive (`game_revive_p2`), TB-enforced P2 healing & 25% emergency auto-heal, KO slot release & death pose, shared-keyboard (`RCTRL`/`RSHIFT`/`T`) & P2 pad controls, persistent active-TB keyboard P2 turn ownership, 140 ms P2 input buffer, independent P2 Always Run & idle pose, live HUD leash badge (`Virgil[P2]`/`[RGP]`/`[UNR]`/`[KO]`), live P2 FOW reveal, save/load KO & transient ownership reset, and deterministic pulsing `unreachable` overlay marker.
