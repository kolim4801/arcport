# SPDX-License-Identifier: GPL-3.0-or-later
# B-041: the scripted demo must emit a byte-identical trace on repeated runs.
execute_process(COMMAND "${ARCPORT}" --trace trace1.csv RESULT_VARIABLE r1)
execute_process(COMMAND "${ARCPORT}" --trace trace2.csv RESULT_VARIABLE r2)
if(r1 OR r2)
  message(FATAL_ERROR "arcport --trace failed (${r1}/${r2})")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files trace1.csv trace2.csv
                RESULT_VARIABLE diff)
if(diff)
  message(FATAL_ERROR "trace not byte-identical across runs")
endif()
message(STATUS "trace determinism OK")
