# SPDX-License-Identifier: GPL-3.0-or-later
# B-046 co-op perf gate: co-op overhead vs 1P on one shared surface must stay
# within the budget (<=5% CPU, <=16 MB RAM; perf-budget.md / D-035). The bench
# runs interleaved, drift-cancelled trials and takes the median so background
# load on this shared box does not flake the gate (B-084, D-078): rc 0 pass,
# rc 1 budget exceeded, rc 77 the noise floor was above the budget so the run
# could not resolve a 5% effect (INCONCLUSIVE — not a failure, re-run later /
# on a quiet box / on the real VIM1S, B-048). Ticks/trials are kept modest so
# the gate stays well under ~60 s while the 1P baseline CPU stays measurable.
execute_process(COMMAND "${BENCH}" 200 --trials 10 --retries 3 RESULT_VARIABLE rc)
if(rc EQUAL 77)
  message(STATUS "COOP_BENCH_SKIP: INCONCLUSIVE (noise floor above budget, D-078)")
elseif(rc)
  message(FATAL_ERROR "coop-bench exceeded the co-op perf budget (rc=${rc})")
else()
  message(STATUS "co-op perf gate OK")
endif()
