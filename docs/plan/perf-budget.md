# Performance budget (R11 — Khadas VIM1S target)

Hard requirement (Ziji 2026-10-30 12:50): the port is as resource-saving as possible and plays on a
**Khadas VIM1S** (ARM64, Amlogic S905Y4, 4× Cortex-A35, ~2 GB RAM class, Mali-G31 MP2, GLES 3.2 / we use GLES2
via Mesa Panfrost or vendor blob — exact driver is **SPIKE B-045**). Low CPU/RAM/GPU, small binary, light deps.
Couch co-op must fit the same budget. This doc is the measurable contract; gates per milestone in phases.md.

## Device facts (what is backed vs SPIKE)
| Fact | Value | Source |
|---|---|---|
| SoC | Amlogic S905Y4, 4× Cortex-A35 (in-order) | Ziji spec |
| Clock | **SPIKE B-045** — assume 1.9 GHz for budgeting until measured | Ziji gave "~1.9 GHz"; confirm on device |
| RAM | ~2 GB class | Ziji spec |
| GPU | Mali-G31 MP2 | Ziji spec |
| GL | GLES 3.2 advertised; engine uses only GLES2 features | Ziji spec; driver = **SPIKE B-045** |

Do not invent further device facts; unknowns are SPIKEs, not assumptions.

## Budgets (target / hard cap)
| Resource | Budget | Justification |
|---|---|---|
| Peak RSS (incl. decoded-art caches) | target **≤256 MB**, hard cap **≤384 MB** | 2 GB − ~0.5 GB OS/compositor/GPU ≈ 1.5 GB usable; stay well under so co-op + no swap. Art cache is the big consumer (D-034). |
| CPU (4× A35 @ 1.9 GHz) | **≤1 core avg (≤25% of 4)** at 60 Hz map scroll; logic tick + software composite < 16.6 ms on one core | A35 is in-order/weak; one 960×600×4 composite ≈ 2.2 MiB/frame is cheap. Sim is integer/fixed-point (D-026) — no FPU pressure. |
| GPU | **one 960×600 texture upload + one scaled quad/frame**, linear filter | Matches handheld (software render → gamescope scale). ~2.2 MiB upload; Mali-G31 MP2 ≪ 1 ms. |
| Binary (engine ELF, stripped, per arch) | target **≤8 MB**, excl. dynamically-linked SDL2/zlib | Small deps (D-033); **gate B-047** enforces (`tools/size-gate.sh`, run in ci-local for x86_64 + aarch64: stripped size ≤ 8 MiB + NEEDED allow-list). |
| Startup (cold → main menu, on device) | target **≤5 s** | Lazy loads only (D-034); **SPIKE** calibrate on device. |
| Co-op overhead vs 1P | **≤5% CPU, ≤16 MB RAM, GPU unchanged** | Single sim, single camera, single surface (D-035); P2 = input routing + per-tick clamp only. |
| Audio (MP3 music + mix) | **≪1% of one core**, peak **≈28 KiB RAM / stream** | Integer mixer + minimp3 stream (D-049). Measured on the box (Intel Xeon, x86_64): decode+resample+mix of 60 s of 44100 Hz stereo MP3 = **≈0.20 s CPU** (≈300× realtime), stream footprint 27796 B (reported by `arc_mp3_stream_peak_bytes`). A35 estimate below. |

B-103 real-map link: stripped size moved from 178,904 B to 301,992 B (+123,088 B) on x86_64, and 198,960 B to 330,272 B (+131,312 B) on aarch64 (both well within the 8 MiB budget).
B-105 real-map input and replay: stripped size moved from 301,992 B to 342,976 B (+40,984 B; fix1) on x86_64, and 330,272 B to 330,296 B (+24 B) on aarch64 (both well within the 8 MiB budget).

## Measuring method — `--stats` / `--stats-csv` (B-042)
Built-in flags, observational only; **never on the logic/determinism path** (D-025/D-026) so they cannot perturb a
trace (the per-frame sample write is O(1) with no heap — the sample ring is allocated once, D-036). `--stats` prints a
human summary (now incl. frame-ms p50/p99 and CPU per-core); `--stats-csv PATH` writes the full field set as a
machine-readable CSV (`field,value,unit`; the renderer name rides a leading `#renderer,...` comment). Nothing is
committed — both are run artefacts (LEGAL §6).

| Budget field | `--stats-csv` column(s) | Meaning |
|---|---|---|
| `frame_ms` p50 / p99 | `frame_ms_p50`, `frame_ms_p99` (+ `frame_ms_avg`/`max`) | wall ms per presented frame (percentiles, nearest-rank) |
| `cpu_ms` total + per-core | `cpu_ms_total`, `cpu_ms_per_core` (+ `cpu_util_cores`, `cpu_cores`) | process user+sys CPU; per-core = total / online CPUs; util = cpu/wall (cores busy avg) |
| `peak_rss_mb` | `peak_rss_mb` | VmHWM (incl. decoded-art cache), `/proc/self/status`, `ru_maxrss` fallback |
| `art_cache_mb` / `evicts` | `art_cache_mb`, `art_cache_evicts` (+ peak/budget/hits/misses) | LRU cache size + eviction count |
| `tex_uploads` | `tex_uploads_per_frame` (+ `upload_bytes`) | texture uploads per frame (must be ≤ 1) |

**Budget gate** — `tools/perf-check --stats FILE.csv [--budget docs/plan/perf-budget.limits]` compares the CSV against
the thresholds and prints a per-field pass/fail table in the `tools/parity-compare` shape (`metric result threshold
status` + a final `PERF: PASS/FAIL`; exit 0 all pass / 1 a field failed or is missing / 2 IO). Thresholds live in
`perf-budget.limits` (`field,op,limit`, op ∈ le/ge/eq) — the hard caps above, kept in a machine-readable sidecar rather
than parsed out of this prose. The percentile/CSV/compare logic is in `src/core/perf.c` (arccore, libc-only), unit-tested
(`perf_unit`) with a headless `--stats-csv` column + gate ctest (`perf_csv`).

## Proxy vs real device
| Stage | Env | Note |
|---|---|---|
| Routine gate | QEMU/Lima **arm64 VM capped to 2 GB RAM + 4 vCPU** (cgroup `cpu.max` quota) | reuses B-022 arm64 VM; `tools/perf-proxy.sh` in ci-local (B-042) runs the short headless scene under the cap and gates via `perf-check`. Cap applied by: an arm64 VM (`ARCPORT_ARM64_VM`), else a cgroup via `systemd-run` (`MemoryMax=2G`+`CPUQuota=400%`→`cpu.max`), else a `ulimit -v` 2 GB address-space fallback (no cpu cap). It **skips cleanly** (never fails ci-local) when no cap can be applied — missing privileges are not a failure |
| Throttle estimate | apply a Cortex-A35 factor to VM numbers | A35 in-order ≪ VM host OoO core; factor = **SPIKE B-045** microbench calibration |
| Final sign-off | real VIM1S device | authority for R11, like the Claw is for parity (D-023) |
The proxy over-reports headroom; a budget met only on the VM but not the throttle estimate is **not** a pass.

## Caching strategy (D-034)
- **Lazy DAT reads**: open archives, read entries on demand; never preload a full archive.
- **mmap where safe**: read-only DAT/PATCH archives mapped read-only; decode from the mapping. Writable/patched data not mmap'd.
- **LRU decoded-art cache** with an explicit byte budget (≈96 MB of the 256 MB target); evict least-recently-used on overflow; count evicts in `--stats`. **Implemented** (B-043/D-047): `src/core/artcache.{c,h}` — generic format-agnostic cache keyed by (vfs path id/hash, sub-key), O(1) hash+intrusive-LRU, pin-on-acquire (in-use entries never evicted), caller-supplied decode (loader) callback (no archive preload, allocation only on miss, zero heap on a hit), `arc_cache_trim()` for the per-map working-set release. Default budget `ARC_CACHE_DEFAULT_BUDGET` = 96 MB. Live wiring into the real renderer + on-device tuning = B-058.
- **No full-archive preload**: HighRes `PreloadLimit 60` / `BroadcastLimit 20` are treated as a memory policy, not a mandate to preload — exact effect is **SPIKE B-044** (what PreloadLimit actually caches).
- Per-map working set = current sector art + visible objects; released on map transition.

## Audio decode cost (D-049, B-012)
Measured on the box (x86_64 Xeon, `build-ci` Debug `-g`, integer mixer + minimp3):
`arcport --play-mp3 tone.mp3 --audio-dump out.wav` on a 60 s 44100 Hz stereo
128 kbps MP3 took **≈0.20 s CPU** over three runs (≈300× realtime), process
VmHWM ≈11.8 MB, per-stream working set **27796 B** (16 KiB input ring + one PCM
frame + minimp3 state; `arc_mp3_stream_peak_bytes`).

Expected A35 cost: the A35 is in-order and much weaker per-clock than this OoO
x86 core — budget a conservative **~10×** slowdown until the B-045 throttle
factor is calibrated. Even at 10× it is ≈2 s CPU per 60 s of audio = **~3.3% of
one A35 core** for continuous music decode, i.e. comfortably inside the "≤1 core
avg" budget with the software composite. A release build with
`-mcpu=cortex-a35 -O2` should be faster; SFX voices are tiny PCM mixes (no
decode). Confirm on-device under load via **B-060** (VIM1S-TESTING T14). If a
future higher-bitrate/longer track ever matters, move MP3 decode off the audio
callback thread (prebuffer) — noted in `src/platform/audio_sdl.h`.

## VFS index footprint (B-050 / B-059 / D-048)
The resident VFS index is part of the RSS budget above. Shared complete directory
prefixes and unique basenames live in one arena; each unique key has an 8-byte
pair of offsets. Flat 20-byte records retain shadowed entries, and the winner
hash table preserves O(1)-average lookup over the original concatenated bytes.
The directory hash is build-only and freed after open. Archive tables are freed
via `dat_detach_index()`; payload reads remain lazy via `dat_read_raw()`.

| Shape | Layout | Index |
|---|---|---|
| Original synthetic: 23 layers / 101657 unique / 158691 entries | B-050 full-key arena | 7.28 MiB (arena 3.40 + records 3.17 + table 1.00) |
| Real Mac install, prior measurement, 2026-10-30: 101657 unique / 160202 entries | B-050 full-key arena | **8.44 MiB** (arena 4.37 + records 3.06 + table 1.00); verify 160202 OK |
| Updated synthetic: 23 archive layers / 101657 unique / 160202 entries; mean full key 53 B incl. NUL | B-059 shared prefixes | **7530477 B (7.18 MiB)**: arena 2459415 B (2.35 MiB), key pairs 813256 B (0.78 MiB), records 3204040 B (3.06 MiB), table 1048576 B (1.00 MiB), plus handles/layers |
| Real Mac install, shared-prefix layout (24 layers incl. 2 loose) | B-059 | **7699371 B (7.34 MiB)**: arena 2626453 B, key pairs 813256 B, records 3204040 B, table 1048576 B; 101657 unique / 160202 entries; verify OK (measured 2026-10-30) |

`test_vfs_bench` asserts mean full-key length ≥45 B (the prior real arena was
~45 B/unique), total retained index ≤**7.5 MiB**, exact counts, and all lookups
against the naive reference. Generated directories vary across 3855 prefixes.
Sorted listing uses temporary reconstructed names and releases them afterwards.
Diagnostic `entry_describe` materialises requested names lazily to preserve its
stable-until-close pointer contract; these optional allocations are included in
`index_bytes`. Verify requests names only on read failures, avoiding that cost
for a successful full verification. `stats` reports arena/key-pair/table/record
bytes; total includes retained capacities and archive handles.

Bot follow-up: `arcport-vfs stats <install>` and `arcport-vfs verify <install>`
on the Mac (B-059). Synthetic success does not establish the real-install size.

## Co-op overhead (B-046) — measured on the x86_64 box

The couch co-op integration (D-046) is budgeted at **≤5% CPU, ≤16 MB RAM, GPU unchanged** vs 1P
(D-035: single sim, single camera, single 960×600 surface — no split-screen / second render target).
`tools/coop-bench` measures it directly: both 1P and co-op do the identical per-frame scene composite
+ checksum on one shared 960×600 surface; co-op additionally runs the leash sim and draws the P2
marker + overlay, so the delta is exactly the co-op overhead.

**Robust CPU measurement (B-084/D-078).** The real overhead is <1%, so on this shared, loaded box a
single 1P-vs-co-op comparison is dominated by background noise (cache/bandwidth contention, migration,
frequency scaling inflate `getrusage` CPU time) — the same code swung ≈ −2.3% … +7.2% against the 5%
budget, flaking the gate. CPU is now measured in-process over **N interleaved, drift-cancelled trials**:
each trial times 1P (B1), co-op (C), then 1P again (B2) back-to-back so both modes see the same load;
the per-trial baseline is `(B1+B2)/2` (cancels slow drift) and the overhead is `C−baseline`; the gate
uses the **median** across trials (a least-contended `min` estimate is reported too). The **noise floor**
is the p90 of the A/A null `|B2−B1|/baseline` (two identical 1P batches ⇒ zero true signal); if it is
**≥ the budget** the run cannot resolve a 5% effect, so the bench reports **INCONCLUSIVE** and re-measures
up to `--retries` times rather than failing on noise (exit 77, treated by the ctest as a non-failing skip).
RAM delta keeps the one-fresh-child-per-mode model: peak RAM is `VmHWM` (or `ru_maxrss`, bytes→KiB on
Darwin), each mode in its own fresh child with its own warm-up, so one mode's peak cannot mask the other's.
A genuine regression stays caught — a test-only `--inject-overhead-pct P` adds P% of baseline per-tick
work to the co-op path; the `coop_bench_regression` ctest injects +20% (with `--no-inconclusive`) and
asserts a nonzero exit.

| Metric | Budget | Measured (box, 200-tick/9-trial `-O0` ci build) | Pass |
|---|---|---|---|
| CPU overhead (median co-op − baseline) / baseline | ≤5% | **~0%** (e.g. 0.06–0.24%; median of interleaved trials, often ~0 or <0) | ✓ |
| Peak RSS delta | ≤16 MB | **~0.1 MB** (fixed demo ctx + fake map; no per-tick heap) | ✓ |
| GPU / texture uploads | unchanged (1/frame) | unchanged — co-op adds no render target, overlay writes the same surface | ✓ |

Method notes: the CPU gate runs as the `coop_bench` ctest **only on the uninstrumented build** —
ASan/UBSan inflate the overlay's many small per-call draws non-uniformly (~4% under ASan), which is
a sanitizer artefact, not A35 behaviour (D-036). On a quiet box the gate passes conclusively; on a
loaded box it reports INCONCLUSIVE (skip) rather than flaking. The arm64 VM proxy over-reports headroom
and the **real VIM1S is the authority** (B-048/T13): these box numbers only show the overhead is
intrinsically tiny (a few integer ops per tick + a bounded overlay, no heap, D-035). Re-run on device
for sign-off.

## Links
Renderer/deps/caching/co-op/perf-gate decisions: D-031..D-036 (DECISIONS.md). Conflicts C15..C19 (conflicts.md).
Backlog: B-042..B-048. Milestone gates: phases.md. Parity interaction: parity.md.
