# SPDX-License-Identifier: GPL-3.0-or-later
# B-011/B-041: the scripted co-op demo must emit a byte-identical trace on
# repeated runs (deterministic leash sim, synthetic input, D-025/D-026).
# A short run proves byte-identical output; determinism holds for any length and
# the full-script transitions (break/mode/regroup/transition) are covered by the
# coop unit test (tests/test_coop.c test_determinism) and the perf bench.
execute_process(COMMAND "${ARCPORT}" --coop --trace coop1.csv --frames 60 RESULT_VARIABLE r1)
execute_process(COMMAND "${ARCPORT}" --coop --trace coop2.csv --frames 60 RESULT_VARIABLE r2)
if(r1 OR r2)
  message(FATAL_ERROR "arcport --coop --trace failed (${r1}/${r2})")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files coop1.csv coop2.csv
                RESULT_VARIABLE diff)
if(diff)
  message(FATAL_ERROR "co-op trace not byte-identical across runs")
endif()
message(STATUS "co-op trace determinism OK")
