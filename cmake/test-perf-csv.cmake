# SPDX-License-Identifier: GPL-3.0-or-later
# B-042: a short scripted headless scene must emit a well-formed --stats-csv
# with the perf-budget columns, and that CSV must pass the budget gate on the
# (over-provisioned) CI host. Nothing is committed — the CSV is a run artefact.
set(CSV "${WORKDIR}/perf-csv-test.csv")
file(REMOVE "${CSV}")

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env SDL_VIDEODRIVER=dummy
          "${ARCPORT}" --frames 90 --stats-csv "${CSV}"
  RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "arcport --frames --stats-csv failed (rc=${rc})")
endif()
if(NOT EXISTS "${CSV}")
  message(FATAL_ERROR "no --stats-csv file written: ${CSV}")
endif()

file(READ "${CSV}" TEXT)
# Header + every perf-budget field the budget gate and consumers depend on.
set(REQUIRED
  "field,value,unit"
  "frame_ms_p50," "frame_ms_p99,"
  "cpu_ms_total," "cpu_ms_per_core," "cpu_util_cores,"
  "peak_rss_mb,"
  "art_cache_mb," "art_cache_evicts,"
  "tex_uploads_per_frame,")
foreach(col ${REQUIRED})
  string(FIND "${TEXT}" "${col}" pos)
  if(pos EQUAL -1)
    message(FATAL_ERROR "--stats-csv missing column '${col}'\n---\n${TEXT}")
  endif()
endforeach()

# The emitted CSV must pass the budget gate on this host (loose hard caps).
execute_process(
  COMMAND "${PERFCHECK}" --stats "${CSV}" --budget "${BUDGET}"
  RESULT_VARIABLE prc)
if(prc)
  message(FATAL_ERROR "perf-check gate failed on the CI host (rc=${prc})")
endif()
message(STATUS "perf CSV columns + budget gate OK")

# Opening a directory must fail; /dev/full also catches buffered close errors.
foreach(bad_path "${WORKDIR}" "/dev/full")
  if(EXISTS "${bad_path}")
    execute_process(
      COMMAND "${CMAKE_COMMAND}" -E env SDL_VIDEODRIVER=dummy
              "${ARCPORT}" --frames 2 --stats-csv "${bad_path}"
      RESULT_VARIABLE bad_rc)
    if(bad_rc STREQUAL "0")
      message(FATAL_ERROR "CSV write failure returned success: ${bad_path}")
    endif()
  endif()
endforeach()

# Modes that bypass CSV reporting must reject the request before doing IO.
foreach(mode trace screenshot-internal play-mp3 audio-dump)
  file(REMOVE "${CSV}")
  execute_process(
    COMMAND "${ARCPORT}" --frames 2 --stats-csv "${CSV}"
            "--${mode}" "${WORKDIR}/unused-input"
    RESULT_VARIABLE mode_rc ERROR_VARIABLE mode_error)
  if(NOT mode_rc STREQUAL "2" OR
     NOT mode_error MATCHES "--stats-csv cannot be combined" OR
     EXISTS "${CSV}")
    message(FATAL_ERROR "CSV incompatible mode ${mode}: rc=${mode_rc}: ${mode_error}")
  endif()
endforeach()
execute_process(
  COMMAND "${ARCPORT}" --window --stats-csv "${CSV}"
          --play-mp3 "${WORKDIR}/unused-input" --audio-dump "${WORKDIR}/unused.wav"
  RESULT_VARIABLE mode_rc ERROR_VARIABLE mode_error)
if(NOT mode_rc STREQUAL "2" OR
   NOT mode_error MATCHES "--stats-csv cannot be combined")
  message(FATAL_ERROR "CSV offline audio was not rejected: ${mode_error}")
endif()
