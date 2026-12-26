# Couch co-op plan (1-2 players, one screen)

## Rules (Ziji, D-012)
1. **P2 never leaves P1's visibility range.** P2's movement target is clamped to tiles P1 can see (same visibility/LOS the game uses for the PC); if P1 moves away, P2 is pulled along (follower catch-up), never teleported through walls.
2. **Both players can press the break key**: real-time → pause; in turn-based it is the original break/end-turn handling. Either player can resume.
3. **Only P1 drives story**: dialogue, quest choices, barter with story NPCs, world map travel, save/load. P2 input is ignored in those UIs (P2 sees them).
4. **P1 chooses which companion slots P2 controls** (party screen, any time out of combat; default: first companion). Uncontrolled companions keep original follower AI.

## Design
- One game simulation, one camera centred on P1 (screen is 960x600; P2 clamped by rule 1 so it always fits).
- Input routing layer: device → player (P1/P2) → action. P2 gets its own cursor sprite colour; inventory/character screens open per player as modal overlays, one at a time (P1 has priority).
- Controlled companion acts like a PC for movement/attack/skills/items; XP and level-up stay with the companion's NPC rules (UAP normal XP, Master Educator off).
- Turn-based: each controlled character takes its own turn; whoever owns it acts. Real-time: both act simultaneously at original speeds (timing parity D-007).
- Original TCP multiplayer code exists (14 mp packet types, re/FINDINGS.md §4) — not used; couch co-op is local only. Online is out of scope.

## Conflicts / open (to resolve in DECISIONS via the Opus plan)
- P2 opening barter with a non-story merchant — allowed? (proposal: yes, unless a dialogue is involved → P1).
- Companion leaves party via script while P2 controls it → control returns to P1's choice menu.
- Rule 1 vs P2-controlled companion told to "wait" in another area → wait is a P1 command; P2 loses control while out of range.

## Acceptance
Two pads (or pad + touch) on handheld; P2 cannot path outside P1 visibility (unit + scripted test); both break keys pause; P2 inputs in dialogue ignored; slot assignment persists in save.
