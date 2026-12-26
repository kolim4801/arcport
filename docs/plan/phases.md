# Phases (per milestone: deliverables, work items, exit tests, deps)

Backlog IDs reference `docs/BACKLOG.md`. Spec IDs reference `docs/plan/spec-areas.md` (SA-*).
**Perf (R11):** from M2 each milestone also passes its `docs/plan/perf-budget.md` gate, measured with `--stats` on the capped arm64 proxy (+ A35 throttle estimate), real VIM1S for final sign-off.

## M0 — Scaffold (done)
- Deliverables: docs, CMake C11 stub, CI x86_64+arm64, check-clean, ci-local, inventory, this plan.
- Exit: plan reviewed by another engine; PR merged. Dep: none.

## M1 — Data layer
- Deliverables: `vfs/` (DAT reader, PATCH0/1/9 overlay, loose `data/`, module search order), `formats/` MES, ART, PRO decoders.
- Work items: B-004 VFS; B-009 MES/ART/PRO; B-010 UAP data as-is; spec SA-01 VFS order, SA-02 ART, SA-03 MES, SA-04 PRO.
- Exit: lists + decodes every file in the user's install without error; load order matches original (B-004); hashes vs manifests.
- Perf: lazy DAT reads + mmap read-only, no full-archive preload; a full VFS scan stays within RSS target (D-034, B-043).
- Dep: SA-01..04 (spec); user data present on box/Mac for data-driven tests.

## M2 — Renderer + input
- Deliverables: `core/` presentation geometry + fixed-ms clock; `platform/` SDL2 window/renderer/audio/input/hw-detect; `ui/` 960x600 layout; map viewer.
- Work items: B-002 render parity; B-007 input (pad/touch/m+kb, arcanum-claw layout); B-008 fixed-ms clock; B-042 `--stats` perf harness (first milestone with a perf gate, D-036); SA-10 terrain/map, SA-11 UI layout (HighRes positions).
- Exit: render parity pixel-diff ≤ tolerance vs Proton (parity.md); input layout table reproduced; map of Shrouded Hills renders.
- Perf: GLES2 backend (D-032) = software composite + 1 texture upload + 1 scaled quad/frame; map scroll ≤1 core avg, frame < 16.6 ms, RSS ≤256 MB on proxy; GLES driver SPIKE B-045.
- Dep: M1 (ART, terrain, PRO); parity harness (B-002 tooling).

## M3 — Objects, movement, timing
- Deliverables: `game/` objects/objlist, map/sector, LOS/visibility, wallcheck, TimeEvent, Anim/AnimFX on fixed-ms clock.
- Work items: B-003 timing harness; B-008 clock; SA-05 MOB/SEC, SA-12 TimeEvent + timing model, SA-13 LOS/visibility.
- Exit: timing traces (scroll, anim cadence, time events) match Proton within tolerance (B-003); walk a map with correct speeds.
- Perf: walk/scroll a populated map inside CPU + RSS budget; art LRU evicts under cap with no leak (D-034, B-043 map-load gate).
- Dep: M2 (render + clock + input); M1 formats.

## M4 — Scripts + dialogue + quests
- Deliverables: `game/` script VM, dialogue runner, quest/journal state.
- Work items: SA-06 SCR/script VM, SA-07 DLG dialogue, SA-14 quest/text_filter; spike S1 (opcode map).
- Exit: scripted run of Shrouded Hills (enter town, trigger scripts, complete a dialogue branch) matches oracle behaviour.
- Perf: scripted run stays in CPU + RSS budget; no per-tick allocation spikes.
- Dep: M3 (objects, time events); M1 (MES for dialogue text).

## M5 — Combat, AI, magick/tech, inventory
- Deliverables: combat RT + TB, AI, MagicTech, Item/inventory, barter.
- Work items: SA-08 combat RT/TB + speeds, SA-09 magick/tech, SA-15 inventory/barter/AutoEquip, SA-16 AI.
- Exit: combat replay parity (same sequence/timing vs oracle within tolerance); inventory + barter work; spells/tech resolve.
- Perf: combat replay inside CPU budget on the A35 throttle estimate.
- Dep: M4 (scripts drive combat triggers); M3 (timing, LOS).

## M6 — Saves, world map, media
- Deliverables: save/load (TFAF/TFAI/GSI, per-map Anim.dat/TimeEvent.dat), world map + random encounters, MP3 music, Bink movies.
- Work items: B-012 media (MP3, Bink); SA-17 save format, SA-18 world map/WMap_Rnd; spikes S3 (save round-trip), S4 (Bink licence).
- Exit: save/load round-trip equals in-memory state; full-playthrough smoke; intro movie + music play.
- Perf: MP3 via minimp3/dr_mp3 (light); Bink path within budget or skippable, no full FFmpeg (D-033/B-035); RSS holds during media playback.
- Dep: M4+M5 (object/combat/quest state to serialize).

## M7 — Couch co-op
- Deliverables: `coop/` player routing, P2 visibility clamp, slot assignment, dual break handling.
- Work items: B-011 co-op per COUCH-COOP-PLAN; SA-19 player-owned actions (from FINDINGS §7).
- Exit: COUCH-COOP-PLAN acceptance (clamp, both break keys, P2 ignored in story UI, slot persists in save).
- Perf: co-op overhead ≤5% CPU, ≤16 MB RAM, GPU unchanged vs 1P — single sim/camera/surface, no split-screen (D-035, B-046).
- Dep: M3 (movement/LOS/clamp), M5 (turns, party), M6 (slot persist in save).

## M8 — Installer
- Deliverables: `installer/` hash check, innoextract call, UAP native layout, config write, desktop/handheld entry; hw detection.
- Work items: B-005 3 questions; B-006 user files + sha256; SA-20 UAP/WeiDU-equivalent layout steps.
- Exit: fresh-VM install from GOG installer and from install dir; each question changes only its setting; wrong-hash → clear error.
- Perf: binary-size gate ≤ target with dep allow-list enforced (D-033, B-047); cold startup ≤5 s on device.
- Dep: M1 (VFS layout target), M2 (hw detection shares SDL), config schema from M2.

## M9 — Legal + public
- Deliverables: neutral name, own icon, disclaimers, LICENSES.md, mod permissions on file, Q1 answered.
- Work items: B-023 lawyer Q1 + neutral name Q2; B-024 outreach (Ziji sends).
- Exit: LEGAL §8 checklist fully ticked; repo made public.
- Perf: full budget met on the **real VIM1S** device = final R11 sign-off (B-048 device test).
- Dep: all prior; blocked on Ziji (Q1-Q3).
