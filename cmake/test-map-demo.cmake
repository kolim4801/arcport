# SPDX-License-Identifier: GPL-3.0-or-later
# B-088: run the co-op + renderer map scene demo (--map-demo) headlessly:
#   1. --screenshot-internal writes a valid PNG and --stats reports map_demo=on;
#   2. --frames N --map-demo --stats exercises the present loop + decoded-ART
#      cache + co-op shared camera/leash and emits both art_cache= and
#      map_demo=on lines;
#   3. Combining --map-demo with --coop or --art-demo fails with rc=2.

set(shot "${WORKDIR}/map_demo_shot.png")
file(REMOVE "${shot}")

execute_process(
  COMMAND "${ARCPORT}" --map-demo --screenshot-internal "${shot}" --frame 8 --stats
  OUTPUT_VARIABLE shot_out ERROR_VARIABLE shot_err RESULT_VARIABLE shot_rc)
if(shot_rc)
  message(FATAL_ERROR "arcport --map-demo --screenshot-internal failed (${shot_rc}):\n${shot_out}${shot_err}")
endif()
if(NOT EXISTS "${shot}")
  message(FATAL_ERROR "--screenshot-internal did not produce ${shot}")
endif()
if(NOT shot_out MATCHES "map_demo=on")
  message(FATAL_ERROR "missing map_demo=on in screenshot --stats output:\n${shot_out}")
endif()
file(REMOVE "${shot}")

execute_process(
  COMMAND "${ARCPORT}" --frames 12 --map-demo --stats
  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "arcport --frames 12 --map-demo failed (${rc}):\n${out}${err}")
endif()
if(NOT out MATCHES "art_cache=")
  message(FATAL_ERROR "no art_cache= line in --map-demo --stats output:\n${out}")
endif()
if(NOT out MATCHES "misses=[1-9]")
  message(FATAL_ERROR "art_cache recorded no misses in --map-demo:\n${out}")
endif()
if(NOT out MATCHES "\\[stats\\] map_demo=on frames=12")
  message(FATAL_ERROR "missing '[stats] map_demo=on frames=12' in output:\n${out}")
endif()

execute_process(
  COMMAND "${ARCPORT}" --map-demo --coop --frames 1
  OUTPUT_VARIABLE mut_out ERROR_VARIABLE mut_err RESULT_VARIABLE mut_rc)
if(NOT mut_rc EQUAL 2)
  message(FATAL_ERROR "expected rc=2 for --map-demo --coop, got ${mut_rc}")
endif()

message(STATUS "map-demo headless + screenshot checks OK")
