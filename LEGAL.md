# Legal notes (not legal advice)

Pattern taken from the sister projects (realmrun LEGAL.md, JA2-native-port LEGAL.md). Open questions: §7.

## 1. Summary
- Code is our own clean-room work, GPL-3.0-or-later. Docs CC BY 4.0.
- The repo and the installer ship **no original game files**. The installer takes them from the user's own GOG/Steam/CD copy and hash-checks them (§5).
- Mods/patches (UAP 2.0.2, HighRes 1.5) are fetched from their official source or taken from the user's copy, and are only redistributed with the author's permission (docs/outreach/, drafts, never sent by bots).
- The repo stays **private** until the compliance checklist (§8) is ticked.

## 2. Rights holders (verify before going public)
| Item | Holder (believed) | Notes |
|---|---|---|
| Arcanum game, data, name | Activision (successor of Sierra/Vivendi; developer Troika Games, defunct) | GOG sells it; "Arcanum" is used only as a factual compatibility statement |
| UAP 2.0.2, High Resolution Patch 1.5 | Drog Black Tooth (terra-arcanum.com/drog) | permission needed to mirror; credit + link always |
| Official mini-modules (Buried Secrets, Hellgate, Time, …) | Troika/Sierra (bundled by UAP) | never shipped by us |
| DDrawCompat (GOG/handheld only) | narzoul | not used by the native engine |
| arcanum-ce | alexbatalov, Sustainable Use License 1.0 | not used as code (D-003) |

## 3. Clean-room roles
- **Spec team** (may look at the user's binaries via REA, run the original under Proton, run arcanum-ce as a black box): writes facts only into `docs/re/` and `docs/spec/` — formats, offsets, function *names*, behaviour, timings. No code, no pseudo-code copied from decompiler output.
- **Implementation team** (writes `src/`): reads only `docs/` and permissively licensed format docs (ArcNET MIT, OpenArcanum MIT, ArcanumFileFormats GPL-3.0). Never reads decompiler output, `gamedata/rea/`, or arcanum-ce source.
- A bot session is one role only; record the role in the PR description.

## 4. Interoperability analysis (EU Directive 2009/24/EC Art. 5(3), Art. 6; AT UrhG §40e)
Ziji owns a licensed copy and directed analysis on 2026-10-30 (D-005). Observation/testing of the running program (Art. 5(3)) is the default.
Decompilation (Art. 6) is limited to what is needed for interoperability of an independently created program, results not used for anything else.
**Open:** the sister projects keep decompilation behind lawyer approval (Q1). Until answered: decompiler output stays in gitignored `gamedata/rea/`, never leaves the box/Mac, and only facts go to `docs/re/FINDINGS.md`.

## 5. Game and mod data
| Component | Installer may | Check |
|---|---|---|
| Original game (GOG/Steam/CD 1.0.7.4 EN) | read from the user's install or GOG installer (innoextract) | sha256 vs `manifests/` |
| UAP 2.0.2 installer | download from official link (terra-arcanum / ModDB mirror) or use the user's copy; mirror only with permission | md5 5174fcb0950214cd75f6edf733f6c828 (ModDB), sha256 TBD |
| HighRes 1.5 | part of UAP; same rule | |
| Our engine | ship | built from source |

## 6. Never commit (enforced by `.gitignore` + `tools/check-clean.sh`)
exe/dll, any game/mod data (dat, PATCHn, art, mes, sec, pro, mob, dlg, scr, bik, mp3, saves), `gamedata/`, `rea/`, Ghidra/REA snapshots, decompiler output, screenshots of original art, personal data/tokens.

## 6b. Tool-output policy (zero name leakage)
`arcport` diagnostics, `--stats` output and installer messages never print file names, path names, basenames, map/location names or any other user-supplied or game-data strings — categories, error codes, errno values and lengths only. Clarification of the clean-room output rule, not a weakening: basenames and user-supplied names count as "names", not just full paths. Enforced by `tests/test_realmap_input.c` and `tests/test_game_gate.c` (ARC-27).

## 7. Open questions for Ziji / a lawyer
- Q1 Is decompile-all of the own exe acceptable for interoperability under AT/EU law, and is our facts-only handling enough? (Blocks public release, not private work.)
- Q2 Neutral public project name (no "Arcanum" in the repo/binary name).
- Q3 Send the permission request to Drog Black Tooth (draft in docs/outreach/)?

## 8. Compliance checklist (before public)
- [x] `tools/check-clean.sh` green on full history (`git log --all --name-only`) — verified 2026-11-16 (ARC-18): script green + full-history filename scan (`git log --all --name-only`) shows no game data, binaries, `gamedata/`, `rea/` or decompiler files ever committed
- [x] no decompiler-derived identifiers or code in `src/` (review + grep) — `FUN_[0-9a-f]`/`DAT_00*`/`__thiscall` grep clean 2026-11-16 (ARC-18); also enforced per-commit by `tools/check-clean.sh`
- [~] neutral name, own icon, disclaimer in README / installer / `--version` — binary `arcport` + README + `--version` disclaimer existed; ARC-18 added the disclaimer banner to `tools/install/arcport-install.sh` and the setup-wizard Welcome screen. Still open: own project icon (Q2 naming decision pending, §7)
- [ ] Q1 answered; mod permissions on file; LICENSES.md for any third-party code — `LICENSES.md` created 2026-11-16 (ARC-18); Q1 (lawyer) and Drog mirror permission (Q3) remain owner-open
- [ ] no personal data (hostnames, user names, tokens) in docs/history — internal round reports still name the build host/user; scrub before making the repo public
