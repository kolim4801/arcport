# SPDX-License-Identifier: GPL-3.0-or-later
# B-031 self-check: parity-compare passes identical captures and fails different
# ones, exercising the full trace + PNG read path on the engine's own output.

# Trace: two identical demo runs must PASS.
execute_process(COMMAND "${ARCPORT}" --trace p1.csv RESULT_VARIABLE a)
execute_process(COMMAND "${ARCPORT}" --trace p2.csv RESULT_VARIABLE b)
if(a OR b)
  message(FATAL_ERROR "arcport --trace failed")
endif()
execute_process(COMMAND "${PARITY}" --trace p1.csv p2.csv RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "identical traces should pass parity (rc=${rc})")
endif()

# PNG: identical frames PASS, different frames FAIL. Screenshots now share the
# compositor path with presentation (D-032): the only per-frame change is a
# small moving sprite, so distinct frames differ by well under the default
# tolerances. Tighten --pct-over for the "different" case so the self-check
# still exercises parity-compare's FAIL path on a genuine, if subtle, delta.
execute_process(COMMAND "${ARCPORT}" --screenshot-internal q1.png --frame 0 RESULT_VARIABLE s1)
execute_process(COMMAND "${ARCPORT}" --screenshot-internal q2.png --frame 0 RESULT_VARIABLE s2)
execute_process(COMMAND "${ARCPORT}" --screenshot-internal q3.png --frame 120 RESULT_VARIABLE s3)
if(s1 OR s2 OR s3)
  message(FATAL_ERROR "screenshot generation failed")
endif()
execute_process(COMMAND "${PARITY}" --png q1.png q2.png RESULT_VARIABLE same)
if(same)
  message(FATAL_ERROR "identical PNGs should pass parity (rc=${same})")
endif()
execute_process(COMMAND "${PARITY}" --png q1.png q3.png --pct-over 0.01 RESULT_VARIABLE differ)
if(NOT differ STREQUAL "1")
  message(FATAL_ERROR "different PNGs should fail parity with rc=1 (rc=${differ})")
endif()
message(STATUS "parity self-check OK")
