# Couch co-op design (1-2 players, one screen)

Implements R6 / D-012. Extends `docs/COUCH-COOP-PLAN.md` with the engine design. One simulation, one camera on P1.

## Model
- `coop/` module: input routing (device → player → action), P2 clamp, slot assignment, dual break.
- P1 = the PC (story owner). P2 = drives one companion party slot chosen by P1; otherwise spectates.
- Enabled only if installer couch co-op = yes (D-010). If no, `coop/` is inert; single-player path unchanged.

## Input routing
| Layer | Behaviour |
|---|---|
| Device→player | First device = P1; second distinct device = P2. Handheld pad = P1, touch = P2 (or second pad). m+kb always P1. |
| Player→action | Same action map as single-player (arcanum-claw / touch / m+kb). P2 uses the same layout. |
| Story UIs (dialogue, quest choice, story barter, world map, save/load) | P1 only; P2 input ignored, P2 may view (rule 3). |
| Per-player modal (inventory, character) | One at a time, P1 priority; opened for the requesting player (COUCH-COOP-PLAN). |
| P2 cursor | own sprite colour, mapped into game coords. |

## P2 visibility clamp (rule 1) — needs SA-13 LOS
- P2's controlled companion movement target is clamped to tiles within P1's current visibility (LOS ∩ on-screen viewport), using the same visibility the game applies to the PC.
- Invariant checked every logic tick (D-024): P2's companion is never outside P1 visibility.
- Visibility is **LOS/radius ∩ the clamped on-screen viewport**: a tile within range but scrolled off screen (e.g. beyond the viewport half-height) is not visible. The check uses the viewport computed for the *proposed* P1 tile so the leash is evaluated against where P1 is moving to. Until SA-13, the fallback radius (7) is intersected with the tile viewport (15×11) for the same reason.
- P1 leash: a P1 move/scroll that would put P2's companion outside visibility is held at the boundary while P2's companion auto-follows on valid pathing (never teleports through walls). P1 is released once the companion is back inside. Auto-follow and out-of-range catch-up use a **deterministic bounded path planner** (small fixed-budget BFS over the walkable callback, no per-tick heap growth; VIM1S-lean) so a single blocking tile does not strand a companion that has a route around it.
  - *Overflow safety (codex findings4):* the planner packs each tile into a 64-bit key `(int64_t)y*map_w + x` and scores squared tile deltas in `int64_t`, so a very wide map cannot truncate/alias visited tiles (which silently strands the companion). Map dimensions are validated up front (`arc_coop_map_valid`: `map_w,map_h > 0` and `map_w*map_h ≤ ARC_COOP_MAP_MAX_TILES`); a rejected map has no in-bounds tiles, so the sim safely no-ops rather than overflowing any tile-index arithmetic.
- Unreachable companion (no path): P1 gets an on-screen hint; P1 `regroup` command pulls the party; map transitions move the whole party as the original does.
- "Wait here" is a P1 command that releases that slot from P2 (it becomes a normal NPC follower state), so the leash never soft-locks P1.
- Applies in both real-time and turn-based.

## Break (rule 2)
- Either player's break key: real-time → pause; turn-based → original break/end-turn handling. Either player can resume. Shared game state; break is global.

## Slot assignment (rule 4)
- P1 assigns which companion slot P2 controls via party screen, any time out of combat; default = first companion.
- Uncontrolled companions keep original follower AI.
- Edge cases (resolved, → D-016+):
  - No companion available: P2 spectates (own cursor, can pan within clamp) until P1 assigns a slot.
  - Controlled companion leaves party (script/death): control returns to P1's choice menu; P2 reverts to spectate.
  - P2 barter with a non-story merchant: allowed only if no dialogue tree is involved; any dialogue → P1 (COUCH-COOP-PLAN proposal adopted).

## Turn-based vs real-time
- TB: each controlled character takes its own turn; the owning player acts on that character's turn. End-turn available to the character's owner. Companion movement (auto-follow, out-of-range catch-up and the explicit `regroup` pull) is a companion action, so it only advances on P2's own turn and is paused by the global break.
- RT: both act simultaneously at original speeds (timing parity D-007); clamp enforced continuously.

## Persistence
- Co-op enabled flag + P2 slot assignment persist in the save (SA-17). Single-player loads a co-op save as P1 controlling all (P2 slot ignored).
- XP/level-up stay with the companion's NPC rules (UAP normal XP, Master Educator off).

## Performance (R11 — same budget, D-035)
Co-op must fit the VIM1S budget (perf-budget.md). One simulation, one camera, one 960x600 surface — **no split-screen,
no second render target**, so GPU cost is unchanged vs 1P. P2 adds only input routing + the per-tick visibility clamp (D-024).
Budget: co-op overhead ≤5% CPU, ≤16 MB RAM, GPU unchanged. Measured with `--stats` (B-046).

## Out of scope
- Original TCP/WON multiplayer (FINDINGS §7) — not used; couch is local only. SA-19 reuses MP packet types only to list player-owned actions for rule 3.

## Acceptance (R6 / B-011)
Two pads (or pad+touch) on handheld; P2 cannot path outside P1 visibility (unit + scripted); both break keys pause/resume;
P2 input ignored in dialogue; slot assignment persists across save/load.
