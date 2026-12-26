# Master plan (summary; detail in docs/PLAN.md once written)
1. Parity target = Ziji's handheld (settings-inventory.md): GOG 1.0.7.4 + UAP 2.0.2 + HighRes 1.5, 960x600 → 1920x1200 fit linear 60 Hz, arcanum-claw controls, touch.
2. Clean-room C11/SDL2 engine (D-001), spec/impl split (LEGAL §3), original files from the user only (D-009).
3. Milestones M0-M9 (ROADMAP.md); critical path VFS → renderer → objects/timing → scripts → combat → saves → co-op → installer.
4. Verification: Proton run of the original is the oracle (render + timing parity, B-002/B-003); Lima VMs for builds; handheld only for final tests.
5. Process: PR-only main, cross-engine review, decisions in DECISIONS.md, handover in HANDOVER.md.
