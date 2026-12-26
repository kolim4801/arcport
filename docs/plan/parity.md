# Parity method (render + timing)

Oracle = the **original** (GOG 1.0.7.4 + UAP 2.0.2 + HighRes 1.5) run under Proton, same mods as the handheld (D-008).
Authority order: handheld (final) > Lima x86_64 VM under Proton (routine) > arm64 (sanity, arm has no Proton → engine-vs-engine only).
arcanum-ce is **not** used as a parity oracle (contamination; D-003) — only the original binary is.

## Capture environments
| Env | Use | Notes |
|---|---|---|
| MSI Claw handheld | final parity sign-off | exact launcher chain in settings-inventory.md; never modify its install |
| Lima x86_64 VM (Mac) | routine CI parity | Proton GE-Proton11-7, prefix mirrors handheld; gamescope `-w 960 -h 600 -W 1920 -H 1200 -S fit -F linear -r 60` |
| Lima arm64 VM (Mac) | build + engine parity | engine-arm64 trace must be bit-identical to engine-x86_64 trace (transitive oracle parity, D-026); spike S6 tries oracle via box64/FEX + Wine |

## Render parity (B-002)
- Target: internal 960x600x32 surface → fit (keep aspect) → linear filter → display; 60 Hz cap (D-006).
- Method: freeze a deterministic scene (fixed map, fixed camera, no RNG anim phase) in both oracle and engine; capture one internal-res frame each.
- Compare **before** upscale (960x600) to isolate the renderer from the scaler; separately assert the scaler (fit rect geometry + linear) by unit test on the geometry module.
- Metrics: per-pixel abs diff; report max channel delta, % pixels over threshold, SSIM.
- Tolerances (initial, refine after first capture): ≥99% pixels within ±2/255; SSIM ≥0.995; no structural/layout difference (UI element positions exact). Palette-conversion rounding is the expected source of small deltas.
- Scaler check: fit rect for 960x600 into 1920x1200 = full 1920x1200 (exact 2x, no pillarbox); for 800x600 (widescreen=no) into 16:10 display = pillarboxed, aspect kept. Unit-tested, no capture needed.
- **VIM1S / GLES2 (R11, D-032):** the fit+linear scale is done by the SDL2 GLES2 driver (one texture upload + one quad). The 960x600 software-composited surface is compared *before* this scale, so render parity is driver-independent; the geometry unit test still asserts the fit rect. Perf of the upload/scale is an R11 gate (perf-budget.md), not a parity metric.

## Timing parity (B-003)
Logic runs on a fixed-ms clock (D-007), never tied to display refresh. Capture wall-clock timestamps of observable events in oracle and engine, same input script.
| Metric | Definition | Tolerance (initial) |
|---|---|---|
| Frame cap | presented frames/s under 60 Hz cap | 60 ±1 |
| Scroll speed | map px/s when scrolling (ScrollFPS 60, ScrollDist 30) | identical px per logic tick; wall ±1 capture frame |
| Animation cadence | ms between frames of a known looping anim | ±1 frame over a loop |
| Game clock | in-game ms advanced per real second (real-time) | identical per tick; wall ±1 capture frame |
| Turn-based | logic ticks per AP action / end-turn resolution | identical tick count; wall-ms ±1 capture frame (16.7 ms) |
| Real-time combat | logic ticks to resolve a scripted exchange | identical tick count; wall-ms ±1 capture frame |

Timing rule (D-025): parity is **exact** in logic ticks for the same input script; the only tolerance is capture jitter (±1 presented frame). Percent tolerances are not allowed for logic timing.

## Tooling
- Capture: engine-side = built-in frame/event trace behind `--trace FILE` (CSV `tick,sim_ms,event,value`;
  integer-only, LF, C locale → byte-identical across runs and arches, B-041) and a `--screenshot-internal FILE`
  that dumps the raw 960x600 (or 800x600) internal frame as PNG before any upscale; oracle-side = external
  (gamescope frame log / screen capture + timestamp overlay), scripted input via the same action list.
  The oracle's gamescope output is 1920x1200, but `parity-compare --png` requires a PNG at the engine's
  internal resolution (960x600, or 800x600 widescreen=no). So the oracle PNG fed to the compare is captured at
  internal resolution — either a nested/internal-res gamescope capture or a clean integer downscale of the output
  back to 960x600/800x600 — before `parity-compare --png`. The timestamp overlay is a separate capture used only
  for timing alignment; it is kept out of the PNG used for pixel comparison so it never perturbs the render diff.
- Compare: `tools/parity-compare` (C) — **implemented** (B-031). Reads two trace CSVs and/or two internal-res PNGs,
  prints a per-metric table, exits nonzero on any fail. Runs on the user's files only; no captures committed (LEGAL §6).
    - `parity-compare --trace A.csv B.csv` — logic columns compared exactly (D-025); any column whose header
      contains `wall` is milliseconds, compared within `--wall-tol MS` (default 17 ≈ ±1 frame).
    - `parity-compare --png A.png B.png` — reports max channel delta, `--pct-over` (default 1.0 % of pixels past
      `--delta`, default 2/255) and mean 8x8-window `--ssim` (default ≥0.995). Thresholds above are the defaults.
    - PNG I/O (D-030): the game binary's writer is libc-only (stored DEFLATE, zero extra deps for the ARM64 target);
      parity-compare's reader is our own chunk/filter decoder over system zlib (8-bit RGB/RGBA, non-interlaced).
- Determinism: integer/fixed-point sim, no float in trace (D-026); the ctest `trace_determinism` runs the scripted
  demo twice and requires a byte-identical CSV; `parity_self` runs parity-compare on the engine's own output
  (identical traces/PNGs pass, a different frame fails). Seed RNG identically where the engine controls it; pick
  scenes/anims with no RNG for the render diff.
- Spikes feeding this: S2 (define capture + tolerances before coding M3 — thresholds above are the initial set,
  refined after the first real oracle capture), K7 (VM vs handheld drift characterized once, documented).

## Oracle capture (B-030, D-045)
The oracle side of the harness is `tools/oracle/` (POSIX sh + awk; ffmpeg/xdotool/wine for the
real capture only). It runs the original under Wine/Proton on the Lima x86 VM (local Wine for
bring-up), records a timing CSV + internal-res PNG checkpoints in the **same schema** the engine
emits, and has a `--dry-run` synthetic mode (no game/X/ffmpeg) that is the CI-tested path
(ctest `oracle`). See `tools/oracle/README.md`.

### Scenarios (data, `tools/oracle/scenarios/*.scn`)
| Scenario | What | Metric | Prepared state |
|---|---|---|---|
| `menu-idle` | main menu, no input, 10 s | frame cadence (60 Hz cap) | none (menu is deterministic) |
| `scroll-test` | hold-scroll a fixed map ~5 s | scroll px/s | fixed save + camera (B-055) |
| `anim-loop` | watch one known looping anim ~6 s | anim fps | fixed save, still camera (B-055) |

### Capture schema
Raw CSV header **`idx,event,value,wall_ms`** (`idx`/`event`/`value` integer-exact, `wall_ms` is the
`wall` column parity-compare compares within `--wall-tol`). PNG checkpoints at the internal
resolution (oracle's 1920×1200 integer-downscaled to 960×600/800×600) feed `parity-compare --png`.

### Two comparison layers
- **parity-compare (B-031)** — per-row trace (logic exact, `wall` ±ms) + per-pixel PNG. This is the
  **engine-vs-engine** determinism path and the **PNG checkpoint** path.
- **`oracle-metrics.sh compare` (B-030)** — aggregate rates for the **oracle-vs-engine timing** path,
  where the oracle's observed `value`/rate is an *optical measurement* (screenshot-derived) and so
  carries capture error that exact logic equality (D-025) can't absorb. Engine-side logic timing is
  still proven exact per tick engine-vs-engine; these tolerances bound only the oracle's measurement.

### Oracle-vs-engine tolerances (initial — refine after the first real capture, B-055)
| Metric | Definition | Tolerance | Rationale |
|---|---|---|---|
| frame-time mean | mean inter-present interval (ms), menu-idle | ±1.0 ms | Both sit at the 16.67 ms 60 Hz cap; over ~600 frames capture quantization averages out, so a >1 ms mean drift is a real cadence difference, not jitter. Note ±1.0 ms around 16.67 ms is ≈56.6–63.8 fps (≈±3.6 fps), looser than the "60 ±1" cap row above; that row stays the engine-side `--stats` gate, this one bounds capture error. Tighten toward ±0.3 ms (= 60 ±1 fps) after B-055. |
| frame-time p95 | 95th-pct inter-present interval (ms) | ±17 ms (≈1 capture frame) | A 60 fps x11grab quantizes intervals to ~16.67 ms, so p95 lands on 16.67 or 33.3 ms; one capture-frame of slack matches D-025's ±1 presented frame. Grab at 120 fps to halve this. |
| scroll px/s | (Δcumulative-px)/(Δwall-s), scroll-test | ±2 % (measurement) | Optical px (landmark/frame-diff + area downscale) has ~±1–2 px/sample error; integrated over a multi-second scroll this is a small %. Not a logic tolerance (D-025) — logic px/tick is exact engine-side; this bounds the oracle's optical measurement only. |
| anim fps | anim frames/s over the loop, anim-loop | ±5 % (≈±1 frame over a short loop) | A ~8-frame, ~1 s loop at 60 fps grab resolves each frame to ±1 capture frame; ±1 frame over the loop ≈ 5 %. Tighten once the real anim's exact length/rate is known (B-055). |

The ms frame-time checks (mean/p95) apply **only to presentation samples** (`present`, `scroll` —
captured at the grab/present cadence). `anim` samples arrive at the animation's own, much lower
cadence (~100 ms at 10 fps), so a 1 ms mean-interval check is meaningless for them; `anim` is bounded
by its **rate** (anim fps ±5 %) instead. `oracle-metrics.sh compare` selects the right checks per the
capture's event token.

### Engine side: `arcport --present-trace`
The engine's logic `--trace` (`tick,sim_ms,event,value`, `src/core/trace.c`) is timed on the
deterministic scripted clock (D-025), so it can never show a presentation stall; `oracle-metrics.sh
adapt` therefore **refuses** it (exit 2). Engine presentation timing comes from
`arcport --frames N --present-trace FILE` (or `--window`): one row per real `SDL_RenderPresent`,
timestamped on the monotonic performance counter, written directly in the oracle schema
(`present` samples, integer `wall_ms`; a second present within the same ms is dropped, never
re-timed). The logic trace stays byte-identical. The `oracle` ctest records a paced present trace
(mean within 1 ms of 16.667) and proves a test-only `--present-delay-ms 40` stall makes the
oracle compare FAIL.

Captures are **rejected** (not silently passed) by `summarize`/`compare` unless every row is well-typed,
the event token is consistent, `wall_ms` is strictly increasing, and there are ≥2 samples.

Capture jitter rule unchanged (D-025): logic is exact in ticks engine-vs-engine; the only
cross-oracle tolerance is capture measurement/jitter as bounded above.

## Reporting
Each parity run writes a short report (metrics vs tolerance, env, date) to the PR, not to git data. Final sign-off requires a handheld run per D-014 (handheld = final tests only).
The oracle timing report is `oracle-metrics.sh compare`'s table; the render report is `parity-compare`'s.
