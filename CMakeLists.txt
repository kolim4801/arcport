# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
project(arcport VERSION 2.1.9 LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(ARCPORT_SANITIZE "ASan+UBSan" OFF)
option(ARCPORT_WITH_SDL "Build the SDL2 frontend" ON)
option(ARCPORT_WERROR "Treat warnings as errors (CI preset)" OFF)

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
  if(ARCPORT_WERROR)
    add_compile_options(-Werror)
  endif()
  if(ARCPORT_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
  endif()
endif()

# --- arccore: pure logic, no SDL (links only libc/libm) ----------------------
add_library(arccore STATIC
  src/core/version.c
  src/core/present.c
  src/core/clock.c
  src/core/gametime.c
  src/core/timeevent.c
  src/core/trace.c
  src/core/scene.c
  src/core/compositor.c
  src/core/compose.c
  src/core/png.c
  src/core/stats.c
  src/core/perf.c
  src/core/artcache.c
  src/core/demo.c
  # B-012 audio: integer mixer + resampler + streaming MP3 decode + WAV writer.
  # All libc/libm only (minimp3 is header-only, vendored); keeps the headless
  # build and determinism tests independent of SDL (D-033/D-038).
  src/core/audio_mix.c
  src/core/sfx_bus.c
  src/core/resample.c
  src/core/mp3_stream.c
  src/core/wav.c)
target_include_directories(arccore PUBLIC src)
# minimp3 (third_party, CC0) is used only by mp3_stream.c; keep it PRIVATE so it
# does not leak into every arccore consumer's include path.
target_include_directories(arccore PRIVATE third_party/minimp3)

# --- arcplat: SDL2 platform layer (optional; headless build drops it) --------
set(ARCPORT_HAVE_SDL 0)
if(ARCPORT_WITH_SDL)
  find_package(SDL2 CONFIG QUIET)
  if(SDL2_FOUND)
    set(ARCPORT_HAVE_SDL 1)
    # SDL presentation, audio output, map prefetch, and background music loading.
    add_library(arcplat STATIC src/platform/present_sdl.c src/platform/audio_sdl.c
      src/platform/prefetch_sdl.c src/platform/music_loader_sdl.c
      src/platform/bik_player_sdl.c)
    target_include_directories(arcplat PUBLIC src)
    target_link_libraries(arcplat PUBLIC arccore SDL2::SDL2)
  else()
    message(STATUS "SDL2 not found: building headless (no window/--frames)")
  endif()
endif()
# --- B-007 input layer (platform-independent core + optional SDL adapter) ----
add_library(arcinput STATIC
  src/input/bindings.c
  src/input/mouse_kbd.c
  src/input/gamepad.c
  src/input/touch.c
  src/input/detect.c
  src/input/script.c)
target_include_directories(arcinput PUBLIC src)      # pure C, no SDL (CLAUDE.md)
# Thin SDL2 adapter: built only when SDL2 is present (reuses ARCPORT_HAVE_SDL).
if(ARCPORT_HAVE_SDL)
  add_library(arcinput_sdl STATIC src/platform/input_sdl.c)
  target_include_directories(arcinput_sdl PUBLIC src)
  target_link_libraries(arcinput_sdl PUBLIC arcinput SDL2::SDL2)
endif()

# --- coop module (B-040/B-011) ----------------------------------------------
# Pure deterministic leash/camera sim + compositor-free debug overlay (D-035),
# plus the integration glue: session (pad roster -> leash, D-046) and the
# scripted co-op demo driver. Split so the pure sim keeps zero deps.
add_library(arccoop STATIC src/coop/coop.c src/coop/overlay.c src/coop/los.c src/coop/owned.c)
target_include_directories(arccoop PUBLIC src)

add_library(arccoopint STATIC
  src/coop/session.c
  src/coop/coopdemo.c
  src/coop/live_input.c)   # B-056: SDL-free live pad -> move translation
target_include_directories(arccoopint PUBLIC src)
target_link_libraries(arccoopint PUBLIC arccore arccoop arcinput)
# --- arcfmt: ART/MES/PRO readers (B-009, D-044) — pure buffer readers --------
# No SDL, no VFS: each reader operates on a (const uint8_t*, size_t) buffer and
# links only libc. Kept a self-contained block to ease merging. See src/fmt/.
add_library(arcfmt STATIC
  src/fmt/fmt.c
  src/fmt/art.c
  src/fmt/mes.c
  src/fmt/object.c
  src/fmt/pro.c
  # SA-05/SA-10 map readers (B-011/B-061, D-053): MOB/SEC reuse the shared
  # SA-04 object codec (object.c); terrain/map-assembly is libc-only (no zlib).
  src/fmt/mapkey.c
  src/fmt/mob.c
  src/fmt/sec.c
  src/fmt/terrain.c
  # SA-17 save-game container reader (B-085, D-081): .tfai/.tfaf/.gsi + the
  # mobile.md/.mdy object streams reuse the same shared SA-04 codec (object.c).
  src/fmt/save.c
  # B-089 ScriptArray probe tooling (D-091)
  src/fmt/scrlink.c
  # B-091 object decoding failure probe tooling (D-096)
  src/fmt/objfail.c
  # B-035 / D-141 clean-room RAD Bink Video container demuxer & integer renderer
  src/fmt/bik.c)
target_include_directories(arcfmt PUBLIC src)
if(ARCPORT_HAVE_SDL)
  target_link_libraries(arcplat PRIVATE arcfmt)
endif()

# --- arcscript: SCR reader + VM + DLG structural reader (B-033/B-062, D-054) -
# Pure buffer readers + a headless interpreter driven by a host-callback struct.
# No SDL, no VFS; links only libc. Self-contained block to ease merging.
add_library(arcscript STATIC
  src/script/scr.c
  src/script/vm.c
  src/script/vmstate.c
  src/script/cond.c
  src/script/condlive.c
  src/script/dlg.c
  src/script/dlgrun.c
  src/script/dlgeval.c)
target_include_directories(arcscript PUBLIC src)

# --- arcgame: SA-18 world-map (B-087, D-083) + SA-15 inventory/barter (B-086, D-082) ---
# Pure, deterministic, integer-only rules module: area/map graph + discovery
# state, travel distance->time charge with a carried remainder, the random-
# encounter trigger/table/pick pipeline, AntiTeleport policy and the co-op P1
# gate. No SDL, no VFS, no file parsing (data rides in injected hooks); links
# only libc. Self-contained block to ease merging. See src/game/.
add_library(arcgame STATIC src/game/worldmap.c src/game/travel.c src/game/inventory.c src/game/barter.c src/game/quest.c src/game/ai.c src/game/magictech.c src/game/combat.c src/game/progression.c src/game/objact.c)
target_include_directories(arcgame PUBLIC src)
target_link_libraries(arcgame PUBLIC arccore arccoop)

# --- arcport executable ------------------------------------------------------
add_executable(arcport src/main.c src/main_media.c)
# B-103: arcport links arcmap and arcmap_vfs for live real-map rendering
# (zlib and VFS transitively per D-120; zlib is on the D-033 allow-list).
# B-129: arcport links arcui for HUD/overlay composition (D-134).
target_link_libraries(arcport PRIVATE arccore arccoopint arcart arcscene arcmap arcmap_vfs arcui)
if(ARCPORT_HAVE_SDL)
  target_compile_definitions(arcport PRIVATE ARCPORT_HAVE_SDL=1)
  # B-056 live co-op input: the SDL<->session glue is compiled into the binary
  # (not arcplat) so arcplat keeps no dependency on the input/coop libs.
  target_sources(arcport PRIVATE src/platform/coop_live_sdl.c)
  target_link_libraries(arcport PRIVATE arcplat arcinput_sdl)
  target_link_libraries(arcport PRIVATE arcgpu)
else()
  target_compile_definitions(arcport PRIVATE ARCPORT_HAVE_SDL=0)
endif()

# --- parity-compare tool (B-031): PNG via system zlib (D-030) ----------------
find_package(ZLIB REQUIRED)
add_executable(parity-compare
  tools/parity-compare.c
  tools/parity_metrics.c
  tools/parity_png.c)
target_include_directories(parity-compare PRIVATE tools)
target_link_libraries(parity-compare PRIVATE ZLIB::ZLIB m)

# --- exe-diff tool (B-021): offsets-only PE32 section differ ---------------
# Runs on the user's own exe files; prints VA/size/count facts only (LEGAL
# 3/4). --verify asserts the FINDINGS 5/5.1 reference numbers. libc only.
add_executable(exe-diff tools/exe-diff.c)

# --- float-gate tool (B-120): static "no float in sim state" gate ------------
# Masks comments/strings/chars, flags float/double types, float headers and
# floating literals; allowlist covers measurement-only + platform/audio files.
add_executable(float-gate tools/float-gate.c)

# --- tests -------------------------------------------------------------------
enable_testing()

add_executable(test_present tests/test_present.c)
target_link_libraries(test_present PRIVATE arccore)
add_test(NAME present COMMAND test_present)

add_executable(test_clock tests/test_clock.c)
target_link_libraries(test_clock PRIVATE arccore)
add_test(NAME clock COMMAND test_clock)

# B-092 SA-12 timing core acceptance tests (T-TIME-1..11, D-097)
add_executable(test_timing tests/test_timing.c)
target_link_libraries(test_timing PRIVATE arccore)
add_test(NAME timing COMMAND test_timing)

add_executable(test_parity tests/test_parity.c tools/parity_metrics.c tools/parity_png.c)
target_include_directories(test_parity PRIVATE tools)
target_link_libraries(test_parity PRIVATE arccore ZLIB::ZLIB m)
add_test(NAME parity_unit COMMAND test_parity)

add_test(NAME version COMMAND arcport --version)
# A negative --frame must be rejected up front (rc 2), not wrap to UINT64_MAX
# and simulate forever (codex coopint r2).
# Exactly rc 2 (usage error), not just any failure (CR #18).
add_test(NAME frame_negative COMMAND sh -c
         "\"$1\" --coop --screenshot-internal \"$2\" --frame -1; test $? -eq 2"
         _ $<TARGET_FILE:arcport> ${CMAKE_CURRENT_BINARY_DIR}/neg.png)
set_tests_properties(frame_negative PROPERTIES TIMEOUT 10)

foreach(t bindings mkb gamepad touch detect)
  add_executable(test_input_${t} tests/test_input_${t}.c)
  target_link_libraries(test_input_${t} PRIVATE arcinput)
  add_test(NAME input_${t} COMMAND test_input_${t})
endforeach()

# SDL adapter test: only when the adapter lib was built (needs SDL2 headers).
if(ARCPORT_HAVE_SDL)
  add_executable(test_input_sdl tests/test_input_sdl.c)
  target_link_libraries(test_input_sdl PRIVATE arcinput_sdl)
  add_test(NAME input_sdl COMMAND test_input_sdl)
endif()

# Scripted integration tests (determinism + parity self-check).
add_test(NAME trace_determinism COMMAND ${CMAKE_COMMAND}
  -DARCPORT=$<TARGET_FILE:arcport>
  -P ${CMAKE_SOURCE_DIR}/cmake/test-trace-determinism.cmake)

add_test(NAME parity_self COMMAND ${CMAKE_COMMAND}
  -DARCPORT=$<TARGET_FILE:arcport>
  -DPARITY=$<TARGET_FILE:parity-compare>
  -P ${CMAKE_SOURCE_DIR}/cmake/test-parity-self.cmake)

if(ARCPORT_HAVE_SDL)
  add_test(NAME frames_headless COMMAND arcport --frames 3 --stats)
  set_tests_properties(frames_headless PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # B-058: the live decoded-ART cache runs under the present loop and its
  # hit/miss/evict/bytes are folded into --stats. A tight budget forces evicts.
  add_test(NAME art_demo_frames COMMAND
    ${CMAKE_COMMAND} -DARCPORT=$<TARGET_FILE:arcport>
    -P ${CMAKE_SOURCE_DIR}/cmake/test-art-demo.cmake)
  set_tests_properties(art_demo_frames PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
endif()

# --- coop tests + perf bench (B-040/B-011/B-046) ---------------------------
# arccoop/arccoopint libs are defined above (before the executable).
add_executable(test_coop tests/test_coop.c)
target_link_libraries(test_coop PRIVATE arccoop)
add_test(NAME coop COMMAND test_coop)

# SA-13 LOS provider + co-op clamp (B-051): can_see geometry/range, LOS blocks
# behind a wall where the radius fallback would not, T-LOS-9 clamp invariant,
# determinism. Pure synthetic grids (no game data), links only the pure sim.
add_executable(test_coop_owned tests/test_coop_owned.c)
target_link_libraries(test_coop_owned PRIVATE arccoop)
add_test(NAME coop_owned COMMAND test_coop_owned)

add_executable(test_coop_los tests/test_coop_los.c)
target_link_libraries(test_coop_los PRIVATE arccoop)
add_test(NAME coop_los COMMAND test_coop_los)

add_executable(test_coop_session tests/test_coop_session.c)
target_link_libraries(test_coop_session PRIVATE arccoopint)
add_test(NAME coop_session COMMAND test_coop_session)

add_executable(test_coop_overlay tests/test_coop_overlay.c)
target_link_libraries(test_coop_overlay PRIVATE arccoopint)
add_test(NAME coop_overlay COMMAND test_coop_overlay)
set_tests_properties(coop_overlay PROPERTIES ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1")

# B-056 live input: the SDL-free translation layer (pad roster -> session,
# stick/dpad -> move intent) + wall-clock bounded catch-up at the demo level.
# Synthetic events only; no SDL, no real hardware (D-025/D-026).
add_executable(test_coop_live tests/test_coop_live.c)
target_link_libraries(test_coop_live PRIVATE arccoopint)
add_test(NAME coop_live COMMAND test_coop_live)

if(ARCPORT_HAVE_SDL)
  add_executable(test_coop_live_sdl tests/test_coop_live_sdl.c
    src/platform/coop_live_sdl.c)
  target_link_libraries(test_coop_live_sdl PRIVATE arcplat arcinput_sdl arccoopint)
  add_test(NAME coop_live_sdl COMMAND test_coop_live_sdl)
endif()


# Co-op demo trace determinism (B-041 shape): same script => byte-identical.
add_test(NAME coop_trace_determinism COMMAND ${CMAKE_COMMAND}
  -DARCPORT=$<TARGET_FILE:arcport>
  -P ${CMAKE_SOURCE_DIR}/cmake/test-coop-trace-determinism.cmake)

# B-046 co-op perf gate: co-op overhead vs 1P over N ticks on one shared
# surface must stay <=5% CPU and <=16 MB RAM (D-035, perf-budget.md). A CPU-
# ratio gate is only meaningful on an uninstrumented build: ASan/UBSan inflate
# the overlay's per-call cost non-uniformly (not representative of the A35
# target, D-036), so the perf assertion is skipped under ARCPORT_SANITIZE while
# the tool still builds and runs. The arm64 VM proxy / real VIM1S is the perf
# authority (D-036/B-048).
add_executable(coop-bench tools/coop-bench.c)
target_link_libraries(coop-bench PRIVATE arccore arccoopint)
add_test(NAME coop_bench_contract COMMAND sh ${CMAKE_SOURCE_DIR}/tests/coop-bench-contract.sh
  $<TARGET_FILE:coop-bench> ${CMAKE_SOURCE_DIR} ${CMAKE_COMMAND} ${CMAKE_CTEST_COMMAND})
if(NOT ARCPORT_SANITIZE)
  add_test(NAME coop_bench COMMAND ${CMAKE_COMMAND}
    -DBENCH=$<TARGET_FILE:coop-bench>
    -P ${CMAKE_SOURCE_DIR}/cmake/test-coop-bench.cmake)
  set_tests_properties(coop_bench PROPERTIES SKIP_REGULAR_EXPRESSION "COOP_BENCH_SKIP:")
  # B-084/D-078: prove the robust median gate still catches a genuine
  # regression (injected synthetic +20% co-op cost must exit nonzero).
  add_test(NAME coop_bench_ram COMMAND ${CMAKE_COMMAND}
    -DBENCH=$<TARGET_FILE:coop-bench>
    -P ${CMAKE_SOURCE_DIR}/cmake/test-coop-bench-ram.cmake)
  add_test(NAME coop_bench_regression COMMAND ${CMAKE_COMMAND}
    -DBENCH=$<TARGET_FILE:coop-bench>
    -P ${CMAKE_SOURCE_DIR}/cmake/test-coop-bench-regression.cmake)
endif()
# --- end coop module -------------------------------------------------------

# ---- B-004 VFS module (self-contained block; see docs/spec/vfs-order.md) ----
# Kept isolated to ease merging with the parallel m2/harness CMake changes.
find_package(ZLIB REQUIRED)
add_library(arcvfs STATIC src/vfs/dat.c src/vfs/vfs.c)
target_include_directories(arcvfs PUBLIC src)
target_link_libraries(arcvfs PUBLIC ZLIB::ZLIB)

# --- arcscrvfs: VFS-backed script/dialog asset stores (B-065d partial slice) --
# Engine-side glue over the pure arcscript readers (which stay libc-only,
# D-054): a number -> resolved-path index over the VFS's *.scr/*.dlg layers,
# decode-on-demand through the SHARED decoded-asset LRU (arc_cache, SA-06 §11
# "same budget"), and the Dialog(4) -> .dlg host-callback bridge.
add_library(arcscrvfs STATIC src/script/scrvfs.c)
target_include_directories(arcscrvfs PUBLIC src)
target_link_libraries(arcscrvfs PUBLIC arcscript arcvfs arccore)

add_executable(arcport-vfs tools/arcport-vfs/main.c)
target_link_libraries(arcport-vfs PRIVATE arcvfs)

add_executable(test_vfs tests/test_vfs.c)
target_link_libraries(test_vfs PRIVATE arcvfs)
add_test(NAME vfs COMMAND test_vfs)

# Synthetic index benchmark (B-050/D-048): builds a 160k-entry / 23-layer index
# from generated names and asserts the compact footprint <= 8 MiB with lookups
# correct against a naive reference. No game data (names/bytes generated).
add_executable(test_vfs_bench tests/test_vfs_bench.c)
target_link_libraries(test_vfs_bench PRIVATE arcvfs)
add_test(NAME vfs_bench COMMAND test_vfs_bench)

# Allocation-failure coverage: #includes dat.c AND vfs.c with an instrumented
# allocator, so it compiles both TUs itself and must NOT also compile/link them
# (via the source or arcvfs) or every vfs/dat symbol would duplicate. zlib is
# still linked for dat.c's uncompress(). See tests/test_vfs_oom.c. CR finding.
add_executable(test_vfs_oom tests/test_vfs_oom.c)
target_include_directories(test_vfs_oom PRIVATE src)
target_link_libraries(test_vfs_oom PRIVATE ZLIB::ZLIB)
add_test(NAME vfs_oom COMMAND test_vfs_oom)

# Regression: `arcport-vfs verify` fails on a layer-less dir (PR #6 finding).
add_test(NAME vfs_verify_empty COMMAND ${CMAKE_COMMAND}
  -DARCVFS=$<TARGET_FILE:arcport-vfs>
  -P ${CMAKE_SOURCE_DIR}/cmake/test-vfs-verify-empty.cmake)

# --- fmt readers (B-009, D-044): synthetic-fixture tests + VFS-backed tool ---
foreach(t art mes pro mob sec terrain save scrlink objfail bik)
  add_executable(test_fmt_${t} tests/test_fmt_${t}.c)
  target_link_libraries(test_fmt_${t} PRIVATE arcfmt)
  add_test(NAME fmt_${t} COMMAND test_fmt_${t})
endforeach()

# ---- B-064 live map loader (SA-05/SA-10 readers -> running map) -------------
# Self-contained block (like the VFS block). arcmap wires arc_sec into a lazy,
# cache-backed (D-034) sector working set and inflates the compressed terrain.tdf
# variants via the system zlib (D-037) — arcfmt itself stays libc-only. The VFS
# bridge (arc_map_source_vfs) is a SEPARATE lib so arcmap + its core unit test
# never link the VFS. arcmap deliberately does NOT link into the arcport game
# binary (adding zlib there would break the D-033 size/dep gate); the live
# render-loop wire-up is B-058.
add_library(arcmap STATIC src/map/maploader.c src/map/proto.c src/map/mapscene.c src/map/objfield.c src/map/walkgrid.c src/map/astar.c src/map/walkwin.c)
target_include_directories(arcmap PUBLIC src)
target_link_libraries(arcmap PUBLIC arcfmt arccore ZLIB::ZLIB arcart arcscene)

add_library(arcmap_vfs STATIC src/map/mapsource_vfs.c src/map/mapscene_vfs.c)
target_include_directories(arcmap_vfs PUBLIC src)
target_link_libraries(arcmap_vfs PUBLIC arcmap arcvfs)

# arcport-fmt bridges the pure readers to the VFS for later real-data checks
# (B-054); only this tool links both arcfmt and arcvfs.
# B-096 links arcmap and arcmap_vfs into arcport-fmt for live map census.
add_executable(arcport-fmt tools/arcport-fmt/main.c tools/arcport-fmt/census.c tools/arcport-fmt/mapload.c tools/arcport-fmt/tilebits.c tools/arcport-fmt/render.c tools/arcport-fmt/objart.c)
target_link_libraries(arcport-fmt PRIVATE arcfmt arcscript arcvfs arcmap arcmap_vfs arcart arcscene arcscrvfs)

# --- script VM tests (B-033/B-062, D-054): synthetic fixtures, no game data --
# test_scr covers the SA-06 §13 reader acceptance tests (incl. the §12 door-trap
# fixture + T-DLG-1) and an ASan fuzz loop; test_vm fires scripts through a mock
# host (incl. the door-trap behaviour). Both link only arcscript (no VFS/SDL).
add_executable(test_scr tests/test_scr.c)
target_link_libraries(test_scr PRIVATE arcscript)
add_test(NAME scr COMMAND test_scr)

add_executable(test_vm tests/test_vm.c)
target_link_libraries(test_vm PRIVATE arcscript)
add_test(NAME vm COMMAND test_vm)
# B-065(d)-host: the concrete SA-06 §6/SA-14 variable-scope host layer driving
# the unchanged headless VM (libc-only, invented script bytes, no game data).
add_executable(test_vmstate tests/test_vmstate.c)
target_link_libraries(test_vmstate PRIVATE arcscript)
add_test(NAME vmstate COMMAND test_vmstate)
# ARC-05: all 53 SCT_* conditions (script-vm.md §5.1) evaluated true+false
# against a synthetic game state + an end-to-end no-halt fire sweep.
add_executable(test_scr_cond tests/test_scr_cond.c)
target_link_libraries(test_scr_cond PRIVATE arcscript)
add_test(NAME scr_cond COMMAND test_scr_cond)
# ARC-19 (audit #1): live condition-world builder — host state -> §5.1 view.
add_executable(test_condlive tests/test_condlive.c)
target_link_libraries(test_condlive PRIVATE arcscript)
add_test(NAME condlive COMMAND test_condlive)
# ARC-06: unknown-action census (visible, assertable), real script-object
# spawns (objact table), and the core object/actor actions dispatched through
# the campaign party hooks — all on synthetic .scr buffers (no game data).
add_executable(test_scr_actions tests/test_scr_actions.c)
target_link_libraries(test_scr_actions PRIVATE arccampaign)
add_test(NAME scr_actions COMMAND test_scr_actions)
# B-065d partial slice: number-keyed .scr/.dlg loads through the VFS + the
# shared decoded-asset LRU + the Dialog(4) bridge, over an invented loose-file
# install (no game data). Links the glue lib, not arcscript alone.
add_executable(test_scrvfs tests/test_scrvfs.c)
target_link_libraries(test_scrvfs PRIVATE arcscrvfs)
add_test(NAME scrvfs COMMAND test_scrvfs)
# B-122/D-127: SA-07 dialogue flow runner + SA-19 story-UI gate + Dialog(4) bridge.
add_executable(test_dlgrun tests/test_dlgrun.c)
target_link_libraries(test_dlgrun PRIVATE arcscript arccoop arcscrvfs)
add_test(NAME dlgrun COMMAND test_dlgrun)
# ARC-04: fail-closed inline dialogue DSL evaluator (conditions + actions),
# synthetic mock state only — links just arcscript (libc-only, no game data).
add_executable(test_dlgeval tests/test_dlgeval.c)
target_link_libraries(test_dlgeval PRIVATE arcscript)
add_test(NAME dlgeval COMMAND test_dlgeval)
# CLI validator regression: skipped/unvalidated frames and trailing bytes fail.
add_executable(test_fmt_cli tests/test_fmt_cli.c)
target_link_libraries(test_fmt_cli PRIVATE arcfmt)
add_test(NAME fmt_cli COMMAND test_fmt_cli $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/fmt_cli_scratch)
add_executable(test_exe_diff tests/test_exe_diff.c)
add_test(NAME exe_diff COMMAND test_exe_diff $<TARGET_FILE:exe-diff>
  ${CMAKE_CURRENT_BINARY_DIR}/exe_diff_scratch)
add_executable(test_float_gate tests/test_float_gate.c)
add_test(NAME float_gate COMMAND test_float_gate $<TARGET_FILE:float-gate>
  ${CMAKE_CURRENT_BINARY_DIR}/float_gate_scratch)

# SCR census regression (Codex CR r2): failed parses must not skew the stats.
add_executable(test_scr_census tests/test_scr_census.c)
add_test(NAME scr_census COMMAND test_scr_census $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/scr_census_scratch)
# DLG census regression (SA-07 §16): aggregate-only counters over synthetic .dlg.
add_executable(test_dlg_census tests/test_dlg_census.c)
add_test(NAME dlg_census COMMAND test_dlg_census $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/dlg_census_scratch)
# SCR vfs census regression (B-065d followup): the store path (number index +
# fetch-by-number + shared LRU) over a synthetic loose-file install; the tool
# output is aggregate-only counters (no paths/names/values, LEGAL §3/§6).
add_executable(test_scrvfs_census tests/test_scrvfs_census.c)
add_test(NAME scrvfs_census COMMAND test_scrvfs_census $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/scrvfs_census_scratch)

# census regression (B-061): lay a synthetic install of loose .sec/.mob/map
# files and assert `arcport-fmt census sec|mob|map` walks them and exits 0.
# All bytes invented; no game data (LEGAL §3).
add_executable(test_map_census tests/test_map_census.c)
target_link_libraries(test_map_census PRIVATE arcfmt)
add_test(NAME map_census COMMAND test_map_census $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/map_census_scratch)
# Bounds the pathological light-count input (portable; no timeout(1) on macOS).
set_tests_properties(map_census PROPERTIES TIMEOUT 60)

# B-096 map/object loading census regression test
add_executable(test_mapload_census tests/test_mapload_census.c)
target_link_libraries(test_mapload_census PRIVATE arcfmt)
add_test(NAME mapload_census COMMAND test_mapload_census $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/mapload_census_scratch)

# B-097 SEC tile ArtID decode and census regression test
add_executable(test_tilebits_census tests/test_tilebits_census.c)
target_link_libraries(test_tilebits_census PRIVATE arcfmt arcart)
add_test(NAME tilebits_census COMMAND test_tilebits_census $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/tilebits_census_scratch)

# B-099 real map ground render regression and projection test
add_executable(test_map_render tests/test_map_render.c)
target_link_libraries(test_map_render PRIVATE arcfmt arcart arcscene arccore arcmap arcmap_vfs arcvfs)
add_test(NAME map_render COMMAND test_map_render $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/map_render_scratch)

# B-103 real map support in arcport (--data/--map-index, headless screenshot, set_center)
add_executable(test_arcport_realmap tests/test_arcport_realmap.c)
target_link_libraries(test_arcport_realmap PRIVATE arcfmt arcart arcscene arccore arcmap arcmap_vfs arcvfs)
add_test(NAME arcport_realmap COMMAND test_arcport_realmap
  $<TARGET_FILE:arcport> $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/arcport_realmap_scratch)

# B-119 fixture dumper: materialises tests/synthetic_install.h on disk so shell
# gates (tools/cross-determinism.sh --mode realmap) can replay --input-script
# against the exact ctest fixture with both the x86_64 and aarch64 binaries.
add_executable(synth_dump tests/synth_dump.c)
target_link_libraries(synth_dump PRIVATE arcart)

# B-105 real map input via action model (mkb/pad/touch), click-to-move, --input-script replay
add_executable(test_realmap_input tests/test_realmap_input.c)
target_link_libraries(test_realmap_input PRIVATE arcfmt arcart arcscene arccore arcmap arcmap_vfs arcvfs arcinput)
add_test(NAME realmap_input COMMAND test_realmap_input
  $<TARGET_FILE:arcport>
  ${CMAKE_CURRENT_BINARY_DIR}/realmap_input_scratch)

# B-100 object ArtID decode and key resolution tests
add_executable(test_objaid tests/test_objaid.c)
target_link_libraries(test_objaid PRIVATE arcfmt arcart arcmap)
add_test(NAME objaid COMMAND test_objaid)

# B-100 object ArtID census acceptance test
add_executable(test_objart_census tests/test_objart_census.c)
target_link_libraries(test_objart_census PRIVATE arcfmt arcart arcmap)
add_test(NAME objart_census COMMAND test_objart_census $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/objart_census_scratch)

# Core unit test: in-memory fixtures only (lazy decode, walkable mask, transition
# trim, compressed==raw terrain, determinism, unified ART+sector cache). Links
# arcmap + arcart (zlib comes PUBLIC from arcmap; arcport binary itself stays
# zlib-free).
add_executable(test_maploader tests/test_maploader.c)
target_link_libraries(test_maploader PRIVATE arcmap arcart)
add_test(NAME maploader COMMAND test_maploader)

# B-106 walkability grid: SEC blockmask + blocking objects derived into a
# bitset at sector-load time (D-125). A* pathing on top = follow-up slice.
add_executable(test_walkgrid tests/test_walkgrid.c)
target_link_libraries(test_walkgrid PRIVATE arcmap)
add_test(NAME walkgrid COMMAND test_walkgrid)

# B-107 bounded integer A* over the walk grid (fixed-capacity open list,
# zero-heap queries); wired into arc_realmap_ctl click-to-move.
add_executable(test_walkwin tests/test_walkwin.c)
target_link_libraries(test_walkwin PRIVATE arcmap)
add_test(NAME walkwin COMMAND test_walkwin)

add_executable(test_astar tests/test_astar.c)
target_link_libraries(test_astar PRIVATE arcmap)
add_test(NAME astar COMMAND test_astar)

# End-to-end over a synthetic loose install through the VFS source adapter.
add_executable(test_maploader_vfs tests/test_maploader_vfs.c)
target_link_libraries(test_maploader_vfs PRIVATE arcmap_vfs)
add_test(NAME maploader_vfs COMMAND test_maploader_vfs
  ${CMAKE_CURRENT_BINARY_DIR}/maploader_vfs_scratch)

# Part (c): prototype registry + MOB/SEC inheritance resolver (in-memory source).
add_executable(test_proto tests/test_proto.c)
target_link_libraries(test_proto PRIVATE arcmap)
add_test(NAME proto COMMAND test_proto)
add_executable(test_objfield_use tests/test_objfield_use.c)
target_link_libraries(test_objfield_use PRIVATE arcmap)
add_test(NAME objfield_use COMMAND test_objfield_use)
# ---- B-058 live decoded-ART cache (arc_cache wired to the ART reader) -------
# Self-contained block. arcart bridges the generic decoded-asset cache (arccore,
# B-043/D-047) to the ART reader (arcfmt, B-009) for the map/scene renderer
# path: the loader reads a .art through a function-pointer file source (the same
# arc_map_source the map loader uses) and decodes one frame into a ready-to-blit
# ARGB blob; visible frames are pinned, the working set is trimmed on transition
# (D-034). arcart is libc-only (arcfmt + arccore, no zlib/VFS) so it links into
# the arcport binary without touching the D-033 size/dep gate. On-device budget
# tuning against real art stays open in B-058 (needs real data, B-048).
add_library(arcart STATIC src/art/artres.c src/art/artsynth.c src/art/artdemo.c src/art/tileaid.c src/art/tileres.c src/art/objaid.c)
target_include_directories(arcart PUBLIC src)
target_link_libraries(arcart PUBLIC arcfmt arccore)

# Unit test: synthetic ART fixtures only (hit/miss, bounded eviction under a
# small budget, transition trim, pin protection, decode-error handling). No
# game data; links only arcart.
add_executable(test_artres tests/test_artres.c)
target_link_libraries(test_artres PRIVATE arcart)
add_test(NAME artres COMMAND test_artres)

# Unit test: ART (dir,frame) interleave semantics + frame-decode robustness
# (ARC-14, audit #11). Synthetic fixtures only; links arcart (-> arcfmt).
add_executable(test_art_interleave tests/test_art_interleave.c)
target_link_libraries(test_art_interleave PRIVATE arcart)
add_test(NAME art_interleave COMMAND test_art_interleave)

add_executable(test_tileaid tests/test_tileaid.c)
target_link_libraries(test_tileaid PRIVATE arcart)
add_test(NAME tileaid COMMAND test_tileaid)

add_executable(test_tileres tests/test_tileres.c)
target_link_libraries(test_tileres PRIVATE arcart arcscene)
add_test(NAME tileres COMMAND test_tileres)

# ---- B-086 SA-15 item / inventory / barter core (self-contained block) ------
# Pure, deterministic, integer-only rules module (docs/spec/inventory-barter.md):
# the container/inventory model (collection membership, gold, stacking, weight/
# encumbrance, equip slots) + barter pricing + InvenSource seeding, over a tiny
# in-memory object store. Links ONLY libc (no SDL/VFS/zlib, no arcfmt): an item
# is reached through this lib's own object/prototype-field hook interface, with
# every PROVISIONAL rule behind a named constant/hook citing its B-078 spike.
# Deliberately NOT linked into the arcport binary (keeps the D-033 size/dep gate
# untouched); the live wire-up rides SA-17/SA-06 later (remaining in B-086).
# arcgame itself (incl. inventory.c/barter.c) is defined in the arcgame block above.

add_executable(test_inventory tests/test_inventory.c)
target_link_libraries(test_inventory PRIVATE arcgame)
add_test(NAME inventory COMMAND test_inventory)

# ARC-02 (audit #9): cumulative XP ladder + no-heal derived pools
# (arcgame/progression.c). Clean-room: thresholds pinned from docs/spec
# facts only — see the derivation notes in src/game/progression.c.
add_executable(test_progression tests/test_progression.c)
target_link_libraries(test_progression PRIVATE arcgame)
add_test(NAME progression COMMAND test_progression)

add_executable(test_barter tests/test_barter.c)
target_link_libraries(test_barter PRIVATE arcgame)
add_test(NAME barter COMMAND test_barter)
# ---- end B-086 block --------------------------------------------------------
# ---- B-087 SA-18 world-map travel core --------------------------------------
# Synthetic fixtures only (areas/route/rate/checks/candidates built in the test;
# a seeded result tape; no game data). Covers T-WM-1..12. Links arcgame.
add_executable(test_worldmap tests/test_worldmap.c)
target_link_libraries(test_worldmap PRIVATE arcgame)
add_test(NAME worldmap COMMAND test_worldmap)
# ---- ARC-11 data-driven world travel + encounter wiring ---------------------
add_executable(test_travel tests/test_travel.c)
target_link_libraries(test_travel PRIVATE arcgame)
add_test(NAME travel COMMAND test_travel)

# ---- B-121 SA-14 quest / rumor / logbook core -------------------------------
# Pure synthetic fixtures only (invented quest/rumor/story ids, mock MES/data2,
# synthetic .scr scripts; no game data). Covers T-QST-1..12 + §16 lifecycle.
add_executable(test_quest tests/test_quest.c)
target_link_libraries(test_quest PRIVATE arcgame arcscript arccoop arccore)
add_test(NAME quest COMMAND test_quest)

# ---- B-124 SA-16 follower and enemy AI core --------------------------------
add_executable(test_ai tests/test_ai.c)
target_link_libraries(test_ai PRIVATE arcgame arccore arccoop arcscript)
add_test(NAME ai COMMAND test_ai)

# ---- B-125 SA-09 magick and tech core ---------------------------------------
add_executable(test_magictech tests/test_magictech.c)
target_link_libraries(test_magictech PRIVATE arcgame arcfmt arccore arccoop)
add_test(NAME magictech COMMAND test_magictech)
# ARC-09 (audit #4 part 1): data-driven spell effects on combat actors
add_executable(test_mt_spellbridge tests/test_mt_spellbridge.c)
target_link_libraries(test_mt_spellbridge PRIVATE arcgame arcfmt arccore arccoop)
add_test(NAME mt_spellbridge COMMAND test_mt_spellbridge)
# ARC-10 (audit #4 part 2): tech crafting with real ingredient instances
add_executable(test_mt_craft_ingredients tests/test_mt_craft_ingredients.c)
target_link_libraries(test_mt_craft_ingredients PRIVATE arcgame arcfmt arccore arccoop)
add_test(NAME mt_craft_ingredients COMMAND test_mt_craft_ingredients)
# ---- end B-125 block --------------------------------------------------------

# ---- B-057 renderer skeleton (software compositor + glinfo probe) -----------
# Isolated block (like the VFS block) to ease merging. The compositor itself
# lives in arccore (pure logic, tested headless); glinfo needs SDL2.
add_executable(test_compositor tests/test_compositor.c)
target_link_libraries(test_compositor PRIVATE arccore)
add_test(NAME compositor COMMAND test_compositor)

if(ARCPORT_HAVE_SDL)
  add_executable(arcport-glinfo tools/arcport-glinfo/main.c)
  target_link_libraries(arcport-glinfo PRIVATE SDL2::SDL2)
endif()

# ---- B-012 audio tests (mixer + resampler synthetic PCM; MP3 via ffmpeg) ----
# Isolated block. The mixer/resampler run on synthetic integer PCM so they are
# deterministic and need no game data. The MP3 decode path is exercised with a
# synthetic sine fixture generated at test time by ffmpeg (no .mp3 is committed;
# LEGAL §6); the test skips-with-reason when ffmpeg is unavailable.
add_executable(test_audio_mix tests/test_audio_mix.c)
target_link_libraries(test_audio_mix PRIVATE arccore)
add_test(NAME audio_mix COMMAND test_audio_mix)

# ARC-15 (audit #13): SFX/sound-scheme Event->Mixer routing — offline integer
# mixing against the software mixer, no audio device, no game data.
add_executable(test_sfx_bus tests/test_sfx_bus.c)
target_link_libraries(test_sfx_bus PRIVATE arccore)
add_test(NAME sfx_bus COMMAND test_sfx_bus)

add_executable(test_resample tests/test_resample.c)
target_link_libraries(test_resample PRIVATE arccore)
add_test(NAME resample COMMAND test_resample)

find_program(FFMPEG_EXECUTABLE NAMES ffmpeg)
add_test(NAME mp3_decode COMMAND ${CMAKE_COMMAND}
  -DARCPORT=$<TARGET_FILE:arcport>
  -DFFMPEG=${FFMPEG_EXECUTABLE}
  -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}
  -P ${CMAKE_SOURCE_DIR}/cmake/test-mp3-decode.cmake)
# --- end B-012 audio tests -------------------------------------------------

# ---- B-043 decoded-art LRU cache (self-contained block) ---------------------
# The cache lives in arccore (pure logic, no SDL/VFS/reader deps; format-
# agnostic — callers supply the decode callback). Unit tests + a synthetic
# stress test that proves resident bytes / RSS stay under the byte budget.
add_executable(test_artcache tests/test_artcache.c)
target_link_libraries(test_artcache PRIVATE arccore)
add_test(NAME artcache COMMAND test_artcache)

add_executable(test_artcache_stress tests/test_artcache_stress.c)
target_link_libraries(test_artcache_stress PRIVATE arccore)
add_test(NAME artcache_stress COMMAND test_artcache_stress)
# B-047: the size/dependency gate itself (forbidden dep via readelf AND objdump).
# ELF-only (GNU ld flags, NEEDED entries), so Linux targets only.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_test(NAME size_gate COMMAND sh ${CMAKE_SOURCE_DIR}/tests/size-gate-test.sh
    ${CMAKE_SOURCE_DIR} ${CMAKE_C_COMPILER})
endif()
# --- end B-043 art cache block -----------------------------------------------

# ---- B-042 perf harness (percentiles + CSV + budget gate) -------------------
# The perf logic lives in arccore (src/core/perf.c, libc-only). perf-check reads
# a --stats-csv report and compares it against docs/plan/perf-budget.limits in
# the parity-compare reporting shape. Unit tests cover the percentile/CSV/
# budget-compare logic on synthetic samples; a ctest runs a short headless scene
# with --stats-csv and validates the emitted columns. Nothing is committed.
add_executable(perf-check tools/perf-check.c)
target_link_libraries(perf-check PRIVATE arccore)

add_executable(test_perf tests/test_perf.c)
target_link_libraries(test_perf PRIVATE arccore)
add_test(NAME perf_proxy COMMAND sh ${CMAKE_SOURCE_DIR}/tests/test-perf-proxy.sh)
add_test(NAME perf_unit COMMAND test_perf ${CMAKE_CURRENT_BINARY_DIR})

# Headless scene -> --stats-csv -> column validation + a perf-check pass. Needs
# the SDL present path (arcport --frames); skipped in a no-SDL configure.
if(ARCPORT_HAVE_SDL)
  add_test(NAME perf_csv COMMAND ${CMAKE_COMMAND}
    -DARCPORT=$<TARGET_FILE:arcport>
    -DPERFCHECK=$<TARGET_FILE:perf-check>
    -DBUDGET=${CMAKE_SOURCE_DIR}/docs/plan/perf-budget.limits
    -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}
    -P ${CMAKE_SOURCE_DIR}/cmake/test-perf-csv.cmake)
  set_tests_properties(perf_csv PROPERTIES TIMEOUT 30)
endif()
# --- end B-042 perf harness --------------------------------------------------

# --- installer (B-005/B-006): synthetic-fixture shell test, no build needed ---
find_program(SH_EXECUTABLE NAMES sh)
if(SH_EXECUTABLE)
  add_test(NAME installer
    COMMAND ${SH_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/installer/test-installer.sh)
endif()

# --- oracle capture (B-030): dry-run schema + compare-path test, no game -----
# Exercises tools/oracle (dry-run synthetic capture) against parity-compare and
# oracle-metrics. Needs only sh+awk; no SDL/ffmpeg/game.
if(SH_EXECUTABLE)
  add_test(NAME oracle
    COMMAND ${SH_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/oracle/test-oracle.sh)
  # ARCPORT lets the test adapt + compare a REAL engine --trace (finding 4); it
  # is only defined when the game binary target exists (not in a headless/no-SDL
  # configure where arcport may be absent — the test skips gracefully then).
  if(TARGET arcport)
    set_tests_properties(oracle PROPERTIES ENVIRONMENT
      "PARITY=$<TARGET_FILE:parity-compare>;ORACLE_DIR=${CMAKE_SOURCE_DIR}/tools/oracle;ARCPORT=$<TARGET_FILE:arcport>")
  else()
    set_tests_properties(oracle PROPERTIES ENVIRONMENT
      "PARITY=$<TARGET_FILE:parity-compare>;ORACLE_DIR=${CMAKE_SOURCE_DIR}/tools/oracle")
  endif()
endif()

# B-054 aggregate census over a generated loose-overlay install.
add_executable(test_fmt_census tests/test_fmt_census.c)
target_include_directories(test_fmt_census PRIVATE src)
target_link_libraries(test_fmt_census PRIVATE arcfmt arcart)
add_test(NAME fmt_census COMMAND test_fmt_census $<TARGET_FILE:arcport-fmt>
  ${CMAKE_CURRENT_BINARY_DIR}/fmt_census_scratch)
set_tests_properties(fmt_census PROPERTIES ENVIRONMENT "ARCPORT_MODULE=Arcanum")

# Stubbed VFS proves prototype lookups enumerate once per source.
add_executable(test_mapsource_vfs tests/test_mapsource_vfs.c src/map/mapsource_vfs.c)
target_include_directories(test_mapsource_vfs PRIVATE src)
add_test(NAME mapsource_vfs COMMAND test_mapsource_vfs)

# ---- B-088 co-op + renderer live map scene (D-090) --------------------------
# arcscene draws visible ground tiles + object sprites + P1/P2 co-op markers
# through the software compositor (src/core/compositor) using the decoded-ART
# cache (src/art/artres, one visible-set pass per frame) and the co-op shared
# camera/leash (src/coop). Links ONLY arccore + arcart + arcfmt + arccoop
# (libc-only, never arcmap/zlib) so it links into arcport without breaking the
# D-033 size/dep gate. The arc_map_loader -> arc_scene_provider adapter lives in
# arcmap (src/map/mapscene.c).
add_library(arcscene STATIC src/scene/scene.c src/scene/mapdemo.c src/scene/realmap_ctl.c src/scene/fow.c src/scene/weather.c)
target_include_directories(arcscene PUBLIC src)
target_link_libraries(arcscene PUBLIC arccore arcart arcfmt arccoop arcinput)

add_executable(test_scene tests/test_scene.c)
target_link_libraries(test_scene PRIVATE arcscene arcmap)
add_test(NAME scene COMMAND test_scene)

add_executable(test_fow tests/test_fow.c)
target_link_libraries(test_fow PRIVATE arcscene)
add_test(NAME fow COMMAND test_fow)
add_executable(test_weather tests/test_weather.c)
target_link_libraries(test_weather PRIVATE arcscene)
add_test(NAME weather COMMAND test_weather)

if(ARCPORT_HAVE_SDL)
  add_library(arcgpu STATIC src/platform/gpu_sdl.c src/platform/gpu_upscale.c
                            src/platform/gpu_async.c src/platform/gpu_fx.c src/platform/gpu_post.c
                            src/platform/gpu_shader.c)
  target_include_directories(arcgpu PUBLIC src)
  target_link_libraries(arcgpu PUBLIC arcscene arcart arcplat SDL2::SDL2 PRIVATE m)

  add_executable(test_gpu_sdl tests/test_gpu_sdl.c)
  target_link_libraries(test_gpu_sdl PRIVATE arcgpu arcmap)
  add_test(NAME gpu_sdl COMMAND test_gpu_sdl)
  set_tests_properties(gpu_sdl PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")

  add_executable(test_prefetch_sdl tests/test_prefetch_sdl.c)
  target_link_libraries(test_prefetch_sdl PRIVATE arcplat arcmap)
  add_test(NAME prefetch_sdl COMMAND test_prefetch_sdl)

  add_executable(test_music_loader tests/test_music_loader.c)
  target_link_libraries(test_music_loader PRIVATE arcplat)
  add_test(NAME music_loader COMMAND test_music_loader)

  add_executable(test_bik_player tests/test_bik_player.c)
  target_link_libraries(test_bik_player PRIVATE arcplat)
  add_test(NAME bik_player COMMAND test_bik_player)

  add_test(NAME map_demo_frames COMMAND
    ${CMAKE_COMMAND}
    -DARCPORT=$<TARGET_FILE:arcport>
    -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}
    -P ${CMAKE_SOURCE_DIR}/cmake/test-map-demo.cmake)
  set_tests_properties(map_demo_frames PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
endif()
# ---- end B-088 block --------------------------------------------------------

# ---- B-126 / B-129 SA-11 UI layout & HUD overlay compositor (D-063 / D-134) -
add_library(arcui STATIC src/ui/layout.c src/ui/hud.c)
target_include_directories(arcui PUBLIC src)
target_link_libraries(arcui PUBLIC arccore arcfmt arccoop)

add_executable(test_ui_layout tests/test_ui_layout.c)
target_link_libraries(test_ui_layout PRIVATE arcui)
add_test(NAME ui_layout COMMAND test_ui_layout)

add_executable(test_ui_hud tests/test_ui_hud.c)
target_link_libraries(test_ui_hud PRIVATE arcui arcinput)
add_test(NAME ui_hud COMMAND test_ui_hud)
# ---- end B-126 / B-129 block ------------------------------------------------

# ---- B-123 SA-08 combat core ------------------------------------------------
add_executable(test_combat tests/test_combat.c)
target_include_directories(test_combat PRIVATE src)
target_link_libraries(test_combat PRIVATE arcgame)
add_test(NAME combat COMMAND test_combat)
# ---- end B-123 block --------------------------------------------------------

# ---- B-128 SA-17 save-game slot coordinator (D-133) --------------------------
add_library(arcsave STATIC src/game/savestate.c)
target_include_directories(arcsave PUBLIC src)
target_link_libraries(arcsave PUBLIC arcfmt arcgame arccoop arccore)

add_executable(test_savestate tests/test_savestate.c)
target_link_libraries(test_savestate PRIVATE arcsave)
add_test(NAME savestate COMMAND test_savestate)
add_executable(test_sec_scripts tests/test_sec_scripts.c)
target_link_libraries(test_sec_scripts PRIVATE arccampaign arcscript arcfmt)
add_test(NAME sec_scripts COMMAND test_sec_scripts)
# ---- ARC-17 (audit #14): headless --game app-level integration gate ----------
# Drives the REAL arcport binary through --game/--start-state scenarios via
# --input-script on the synthetic install fixture (see tests/test_game_gate.c).
# On no-SDL builds the gate skips — ARC-35: the skip exits GAME_GATE_SKIP_RC
# (42) and CTest maps it to a "Skipped" verdict via SKIP_RETURN_CODE, so a
# skipped app gate can never count as "Passed"; the release verification run
# (tools/ci-local.sh) exports ARCPORT_GAME_GATE_STRICT=1 and fails instead.
add_executable(test_game_gate tests/test_game_gate.c)
target_compile_definitions(test_game_gate PRIVATE GAME_GATE_SKIP_RC=42)
target_link_libraries(test_game_gate PRIVATE arcart)
add_test(NAME game_gate COMMAND test_game_gate)
set_tests_properties(game_gate PROPERTIES
    ENVIRONMENT "ARCPORT_BIN=$<TARGET_FILE:arcport>"
    SKIP_RETURN_CODE 42
    TIMEOUT 120)
# ARC-35: pin both outcomes of the no-SDL skip — dedicated exit code -> CTest
# "Skipped", ARCPORT_GAME_GATE_STRICT=1 -> hard failure (fail-closed release
# verification), plus the CTest SKIP_RETURN_CODE declaration itself.
add_test(NAME game_gate_skip_contract COMMAND sh ${CMAKE_SOURCE_DIR}/tests/game-gate-skip-contract.sh
  $<TARGET_FILE:test_game_gate> ${CMAKE_SOURCE_DIR} ${CMAKE_COMMAND} ${CMAKE_CTEST_COMMAND})

# ARC-36 (audit #15 rest, LEGAL §6b): installer runtime output contract —
# error AND success messages of packaging/linux/install never print user
# paths or game file paths (generic placeholders only).
add_test(NAME installer_output_contract COMMAND sh ${CMAKE_SOURCE_DIR}/tests/installer-output-contract.sh
  ${CMAKE_SOURCE_DIR})
# ---- end B-128 block ---------------------------------------------------------

# ---- B-127 unified campaign host & playable vertical slice (D-132) ----------
add_library(arccampaign STATIC src/game/campaign.c)
target_include_directories(arccampaign PUBLIC src)
target_link_libraries(arccampaign PUBLIC arcgame arcscript arcscrvfs arcfmt arccoop arccore)

target_link_libraries(arcport PRIVATE arccampaign arcsave)

add_executable(test_campaign tests/test_campaign.c)
target_link_libraries(test_campaign PRIVATE arccampaign)
add_test(NAME campaign COMMAND test_campaign)
# ---- end B-127 block --------------------------------------------------------
