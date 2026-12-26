# Architecture (target)

**Target devices:** x86_64 + aarch64 Linux; the **Khadas VIM1S** (ARM64 Amlogic S905Y4, 4× Cortex-A35, ~2 GB RAM,
Mali-G31 MP2, GLES2) is a hard resource target (R11). Memory/CPU/GPU/binary budgets + measuring method: `docs/plan/perf-budget.md`.

```
src/
  core/      arccore lib — PURE LOGIC, links only libc/libm (no SDL):
               version        version string + fan-project disclaimer
               present        presentation geometry (960x600 -> output, fit, linear)
               clock          integer-ms game clock, fixed logic tick, injectable time source (B-008)
               trace          deterministic integer-only CSV trace writer (B-041)
               scene          placeholder deterministic test-pattern renderer + checksum (until M2)
               compositor     software compositor (B-057, D-043): ARGB surface, clipped rect-fill,
                              palette-indexed keyed blit, dirty-rect tracking; integer-only, no heap/frame
               compose        deterministic compositor demo scene driving the present path (not the game renderer)
               png            libc-only PNG writer (stored DEFLATE) for --screenshot-internal
               stats          frame-time / CPU / peak-RSS collector for --stats
               demo           scripted deterministic sim driving clock + trace
  input/     arcinput lib — platform-independent input (B-007, D-039): action model
             (integer, per-player P1/P2), pure translators (mouse+kbd / gamepad virtual
             cursor / touch gestures), bindings (claw defaults + text config), hardware
             detection + 2-player pad roster. No SDL here.
  platform/  arcplat lib — SDL2 only (dropped in a headless build):
               present_sdl    window, GLES2 backend (D-032) — software-composite 960x600 ARGB
                              → 1 streaming texture, dirty-rect upload/frame → 1 linear-scaled quad
                              into arc_present_fit, 60 Hz ms pacing, --frames headless, --stats;
                              --renderer=auto|gles2|software selects the backend (B-057, D-043)
               input_sdl      SDL_Event -> abstract arc_input_event adapter (arcinput_sdl)
             (future) audio, hw detection
  main.c     CLI: --version/--trace/--screenshot-internal/--frames/--window/--stats/--widescreen=0/--renderer
  vfs/       DAT archives, PATCHn overlays, loose files, module search order        (M1)
  formats/   ART, MES, SEC, PRO, MOB, DLG, SCR, terrain/map, saves (TFAF/TFAI/GSI)  (M1)
  media/     MP3 music, sound banks, Bink movies                                    (M6)
  game/      objects, map/sector, LOS/visibility, combat RT/TB, AI, magic/tech, dialogue, script VM
  ui/        original UI layout at 960x600 (HighRes positions)
  coop/      player routing, P2 clamp, slot assignment, break handling              (M7)
             coop.{c,h} (B-040): pure deterministic leash + camera sim — single
             sim, single P1-centred camera, single 960x600 view (D-035, no split
             screen); integer-only state (D-026), O(1)/tick, no per-tick heap.
             World is queried via function pointers (walkable? / visible? / map
             size) so it is independent of render/SDL/VFS and tests use a fake
             map. Visibility metric via the `visible` hook (SA-13 LOS) with a
             Chebyshev-radius fallback (D-040). Leash = hold P1 at boundary +
             companion auto-follow on valid paths (never through walls); regroup
             pulls, wait-here releases the slot, transition moves the party.
  installer/ hash check, innoextract call, UAP layout                               (M8)
tools/       parity-compare (B-031) + parity_metrics/parity_png (PNG read via zlib, D-030);
             arcport-glinfo (B-057/B-045) GLES2 probe: SDL video + render driver, GL_VENDOR/
             RENDERER/VERSION, GL_MAX_TEXTURE_SIZE, NPOT support; "no GLES2" → exit 0
tests/       unit tests; data-driven tests skip when no user data present
cmake/       toolchain-aarch64-linux-gnu.cmake; ctest driver scripts
```
Rules: C11 (`-std=c11`, no GNU extensions); no globals across modules without a header;
logic tick fixed-ms and decoupled from display refresh (D-007); no float in sim state so
traces are bit-identical across arches (D-026). The renderer draws to a 960x600 (or 800x600)
ARGB8888 surface, uploaded once per frame, then SDL scales with a linear filter into the
arc_present_fit rect. Renderer backend is forced to GLES2 for the ARM64 target (VIM1S, D-032)
with a logged fallback. arccore never depends on SDL, so logic + determinism + parity tooling build headless.
Input rules (B-007, D-039): `src/input/` is pure C with no SDL/OS types, so each translator and the detection/assignment policy is unit-tested headless. Action state is integer only (no float) — the gamepad virtual cursor uses fixed-point subpixel accumulation and touch gesture timing uses integer ms from the fixed clock — so an input script yields a bit-identical action stream on x86_64/aarch64 (D-025/D-026). No per-event heap allocation (caller-owned action buffer). The SDL2 frontend feeds `arc_input_event` via `src/platform/input_sdl.c`.
Resource rules (R11, perf-budget.md): lazy DAT reads + mmap + LRU art cache, no full-archive preload (D-034); dep allow-list (D-033); peak RSS ≤256 MB target; `--stats` for frame ms / CPU / RSS, observational only (D-036); co-op in the same budget (D-035).

## vfs module (B-004, SA-01)
- `src/vfs/dat.{c,h}` — one DAT/PATCHn container reader. On open it reads only the 28-B footer and the entry table (byte-wise little-endian, no unaligned casts, no float), rejects non-DAT files (bad magic/footer, e.g. `unins000.dat`), stores a compact lower-cased name arena, and skips `0x400` directory pseudo-entries. Payloads are read and zlib-inflated **lazily** in `dat_read()` (never preloaded), so index memory stays tiny for a ~40-archive install (`arcport-vfs verify` prints it). Inflate = system zlib (D-037).
- `src/vfs/vfs.{c,h}` — overlays all layers in SA-01 §4 order (later wins) into one case-insensitive, backslash-keyed namespace via a resizing FNV-1a hash table; `arc_vfs_read/exists/enumerate` with `*`/`?` globbing. The overlay order and the within-layer ordering choices (spikes V1/V2/V3) are isolated in one `enum vfs_order` + `build_layers()` so they can change once observed under Proton; active module defaults to `Arcanum` (`ARCPORT_MODULE` to override).
- `tools/arcport-vfs` — `verify` / `ls` / `cat` over an install dir. Data-driven tests are gated on `ARCPORT_DATA_DIR`; unit tests (`tests/test_vfs.c`) cover the §5 vector byte-for-byte, corruption/truncation, overlay, case/slash, loose overrides, and an ASan fuzz loop.

## script module (B-033/B-062, SA-06, D-054)
`src/script/` is the `arcscript` library — pure C, links only libc (no SDL/VFS), same discipline as `src/fmt` (D-044): buffer in, integer-only, bounds-checked, error codes not aborts.
- `scr.{c,h}` — SCR reader. Validates the 64-B prefix + N×132-B condition/then/else entries (44-B actions, 8 `(op_type u8, op_value i32)` operand slots) with 64-bit byte accounting (`64 + num*132`, no wrap), owns a copy, decodes entries on demand into caller structs (zero heap per decode). Carries the SCT/SAT/SVT/SFO/SAP/SF enums (names are facts from ArcNET; effects UNVERIFIED), SF-flag helpers, the 12-B `GameObjectScript` link reader (`arc_gos`), and a normalising writer (`hdr_*`/`ptr`=0, `max_entries==num_entries`) for byte-exact round-trips.
- `vm.{c,h}` — headless interpreter. `arc_vm_fire(sap, triggerer, attachee)` runs entry[sap] (index == attachment point) behind a struct of host function pointers (`arc_vm_host`, all optional) so the engine plugs in and tests use a mock host. Firm opcodes (flow control, local/global flags, assign/arithmetic, `Eq`/`Le`, plus `FloatLine`/`PrintLine`/`Dialog`/`Random`/story-state bridges) run directly; every other in-range opcode is UNVERIFIED → host callback + a per-opcode census counter; out-of-range opcodes are counted and skipped. Operands stay raw pairs resolved via `arc_vm_value()`/`arc_vm_focus()` under a **provisional** slot convention (D-054/§12) pending the B-062 signature table (S1a). Deterministic + bounded: ≤`ARC_VM_MAX_STEPS` entries/fire, zero heap per fire (`arc_vm` caller-allocated), `Random`/time from the host's seeded PRNG/clock (D-025/D-026).
- `dlg.{c,h}` — structural DLG reader: only the SA-06 §9 7-field cp1252 split (`num`/`iq`/`response_val` ints; `str`/`conditions`/`actions` opaque spans — the expression DSL is SA-07).
- `tools/arcport-fmt` adds `info|dump scr` and `census scr|dlg <install_dir>` (walks every `.scr`/`.dlg` via the VFS, prints SA-06 §14 aggregate stats only — histograms, distinct `(opcode,slot,op_type)` tuple counts, SAP/SF counts — never a byte/text/operand value). Tests: `tests/test_scr.c` (§13 + §12 door-trap + round-trip + ASan fuzz), `tests/test_vm.c` (mock-host fires incl. door-trap, Goto cap, census paths).

## Build / presets
- `cmake --preset ci` / `--build --preset ci` / `ctest --preset ci` — Ninja, `-Werror`.
- `cmake --preset ci-asan` — adds ASan+UBSan. `cmake --preset arm64` — aarch64 cross (needs the toolchain).
- `-DARCPORT_WITH_SDL=OFF` builds headless (no window/`--frames`; `--trace`/`--screenshot-internal` still work).
- `sh tools/ci-local.sh` runs check-clean + the `-Werror` build + the sanitizer build + the arm64 cross smoke.
