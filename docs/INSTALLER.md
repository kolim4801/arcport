# Installer

## Principle (D-009)
The installer ships **no original game files**. It asks the user for their own copy (GOG installer `setup_arcanum_*.exe` via innoextract, an existing GOG/Steam install dir, or CD), checks sha256 against `manifests/`, and copies/links into the data dir.
Mods (UAP 2.0.2 incl. HighRes 1.5): downloaded from the official link or taken from the user's file, hash-checked; we mirror only with written author permission.

## Exactly three questions (D-010)
1. **Widescreen?** yes (default) = 960x600 16:10 (HighRes) · no = 800x600 4:3, pillarboxed.
2. **Input mode:** touch / controller / mouse+keyboard. Default from hardware detection: touchscreen + built-in pad (handheld) → controller (touch also active); pad only → controller; no pad → mouse+keyboard; touch only → touch.
3. **Couch co-op?** yes/no (enables P2 join + slot UI).

Everything else is always installed: UAP 2.0.2 with all handheld components (MODS.md), all modules, presentation 960x600 → display, fit, linear, 60 Hz (D-006), original timing (D-007).

## Steps
detect hardware → locate/verify original files → fetch/verify UAP → apply UAP data layout (native, no Windows exe run; WeiDU-equivalent steps documented by spec team) → write config → desktop entry / handheld launcher entry.
Never touch an existing original install (copy, never modify in place).

## Usage (`tools/install/arcport-install.sh`, B-005/B-006, D-041)
POSIX sh + coreutils only; `innoextract` is needed **only** when the source is a GOG `.exe`.

Interactive (asks exactly the three questions; hardware picks the input default):
```
tools/install/arcport-install.sh --source ~/Games/GOG/Arcanum --data-dir ~/.local/share/arcport
```

Non-interactive (tests / VIM1S) — `--yes` plus flags (or `ARCPORT_*` env):
```
tools/install/arcport-install.sh --yes \
  --source <GOG .exe | install dir | CD mount> \
  --data-dir <fresh dir> \
  --manifest manifests/gog-1.0.7.4-en.sha256 \
  --widescreen 1 --input controller --coop 2
```
- `--widescreen 0|1` (800x600 4:3 pillarboxed | 960x600 16:10), `--input touch|controller|mkb`, `--coop 1|2`, or `--answers widescreen=y,input=controller,coop=2`.
- `--source` auto-detected if omitted (GOG/Steam/CD common paths, D-027); if none found the installer errors asking for it (a required input, not a 4th question).
- Mods: `--uap <your UAP 2.0.2 .exe>` or `--uap-url <official link>` (terra-arcanum/moddb/nexusmods only), hash-checked (md5 `5174fcb0…`); nothing is mirrored (LEGAL §5).

Exit codes: `0` ok · `1` file verification failed (missing/wrong hash) · `2` usage/config error · `3` missing dependency (e.g. innoextract for a `.exe` source).

**Verification manifest:** the installer is manifest-driven. The vanilla GOG 1.0.7.4 EN manifest (`manifests/gog-1.0.7.4-en.sha256`) is **not produced yet** — it ships as an entry-less stub and the installer aborts with a clear pointer to **B-052** until the spec team fills it. `manifests/handheld-2026-10-30.sha256` is the *modded* handheld set and must not be used to verify a vanilla source. Tests use synthetic fixtures (`tests/installer/test-installer.sh`, ctest `installer`).

The installer never writes into the source copy (it refuses a `--data-dir` inside the source) — it copies the verified files into the new data dir.
