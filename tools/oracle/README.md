<!-- SPDX-License-Identifier: CC-BY-4.0 -->
# Oracle capture harness (B-030, spec/tooling)

Records the **original** game (GOG 1.0.7.4 + UAP 2.0.2 + HighRes 1.5, the
"oracle", D-008/D-022) running under Wine/Proton into the **same CSV + PNG
schema** the engine emits, so `tools/parity-compare` and `oracle-metrics.sh` can
diff oracle vs engine. This is the oracle side of the parity harness; the
engine side (`--trace`, `--screenshot-internal`) already landed with m2/harness.

> **Legal (LEGAL §3, §6; CLAUDE.md spec role).** The game path is supplied at
> runtime and lives **outside** this repo; these scripts only *launch* it and
> never modify the source install. Captures (CSV/PNG/video) are the user's own
> and are **never committed** — `oracle-capture.sh` refuses an `--out` inside the
> repo work tree. No game bytes, screenshots of game art, or trademarks enter git.

## Files
| File | Role |
|---|---|
| `oracle-capture.sh` | run the oracle for a scenario → raw timing CSV + internal-res PNG checkpoints. `--dry-run` synthesizes a capture with no game/X/ffmpeg. |
| `oracle-synth.sh` | deterministic synthetic capture (used by `--dry-run` and the `oracle` ctest). |
| `oracle-metrics.sh` | reduce a capture CSV to the parity.md aggregate metrics (`summarize`), compare two captures with tolerances (`compare`), `adapt` refuses the sim-clock engine `--trace` (use `arcport --present-trace`, measured, same schema). |
| `scenarios/*.scn` | the capture scenarios **as data** (settings + an allow-listed action DSL). |

## Schema (what parity-compare + oracle-metrics consume)
One raw CSV per scenario, header **`idx,event,value,wall_ms`**:

| column | meaning | compared how |
|---|---|---|
| `idx` | 0-based sample ordinal | exact (forces row alignment) |
| `event` | `present` \| `scroll` \| `anim` | exact |
| `value` | observed integer: scroll = cumulative px, anim = loop frame index, present = 0 | exact engine-vs-engine; a *measurement* quantity oracle-vs-engine (see below) |
| `wall_ms` | wall-clock ms since scenario start | within tolerance (header contains `wall` ⇒ parity-compare treats it as ms) |

PNG checkpoints are written at the engine's **internal resolution** (960×600, or
800×600 with `--internal 800x600`) — the oracle's 1920×1200 on-screen frame is
integer-downscaled before comparison, so the pixel diff isolates the renderer
from the scaler (parity.md "Render parity"). `parity-compare --png` reads them.

## Two comparison layers (why two tools)
- **`parity-compare` (B-031)** — per-row trace diff (logic columns exact, `wall`
  columns within ms) + per-pixel PNG diff. This is the **engine-vs-engine**
  determinism path (D-025/D-026) and the **PNG checkpoint** path.
- **`oracle-metrics.sh compare` (B-030)** — aggregate rates: frame-time mean/p95,
  scroll px/s, anim fps, with the rate tolerances parity-compare can't express.
  This is the **oracle-vs-engine timing** path: the oracle's `value` (scroll px,
  anim phase) is an *optical measurement*, so rates are compared with a
  measurement tolerance rather than exact logic equality. Tolerances + rationale
  live in `docs/plan/parity.md` ("Oracle capture (B-030)"); defaults in
  `oracle-metrics.sh` are kept in sync with that table.

## Dry-run (no game — this is the CI-tested path)
```sh
# Synthetic capture + aggregate metrics, no game/X/ffmpeg:
sh tools/oracle/oracle-capture.sh --scenario menu-idle --dry-run --out /tmp/ora
sh tools/oracle/oracle-metrics.sh summarize /tmp/ora/menu-idle.csv

# Compare an (oracle) capture against an (engine) capture:
sh tools/oracle/oracle-metrics.sh compare /tmp/ora/menu-idle.csv /tmp/eng/menu.csv

# Same schema through parity-compare (wall alignment):
build-ci/parity-compare --trace /tmp/ora/menu-idle.csv /tmp/eng/menu.csv

# Record the REAL engine present loop (measured monotonic timestamps, already in
# this schema), then compare the original game capture against the engine:
SDL_VIDEODRIVER=dummy build-ci/arcport --frames 600 --present-trace /tmp/eng/menu.csv
sh tools/oracle/oracle-metrics.sh compare /tmp/ora/menu-idle.csv /tmp/eng/menu.csv
# (The logic --trace is sim-clock only; `adapt` refuses it.)
```
The `oracle` ctest exercises the schema + both compare paths this way, including
a real `arcport --present-trace` (paced mean ≈16.67 ms) and an injected
`--present-delay-ms` stall that must FAIL the compare.
Invalid captures (malformed rows, mixed events, non-increasing timestamps, a
single sample) are rejected with exit 2 rather than silently passing.

## Real capture (needs the user's install — first run is B-055)
On the Lima **x86_64** VM (routine oracle, parity.md "Capture environments"):
Proton/GE prefix mirroring the handheld, gamescope
`-w 960 -h 600 -W 1920 -H 1200 -S fit -F linear -r 60`. A local Wine install
also works for bring-up.
```sh
# Xvfb host + launch + capture (output stays OUTSIDE the repo):
Xvfb :99 -screen 0 1920x1200x24 & export DISPLAY=:99
# Only frame cadence is accepted today, and only with the explicit opt-in;
# scroll/anim and winedbg-fps are refused until B-055.
sh tools/oracle/oracle-capture.sh --scenario menu-idle --experimental-change-cadence \
   --game "$HOME/Games/arcanum/Arcanum.exe" --prefix "$HOME/.wine-arcanum" \
   --out "$HOME/arcanum-oracle-out"
```
Frame-timestamp source (`--ts-method`): `x11grab-change` (default — ffmpeg
`mpdecimate,showinfo` pts of content-changed frames; needs
`--experimental-change-cadence` until B-055 because a static scene under-reports presents) or `winedbg-fps` (present log; **B-055 stub** — the exact
`WINEDEBUG=+fps` line format under the user's DirectDraw/DDrawCompat path is
confirmed against Ziji's install first). For the static main menu, use a lightly
animated menu element or the present-log cross-check.

### Deferred to B-055 (needs Ziji's install)
- Finalize the `winedbg-fps` present-log parse for the game's DirectDraw path.
- Per-sample `value` extraction for scroll (landmark px) and anim (phase index) —
  the skeleton records the frame-change timeline; optical px/phase extraction is
  tuned against the real scene.
- A prepared, deterministic save/camera for `scroll-test` and `anim-loop`.
- The first real oracle capture → refine the parity.md tolerances.
