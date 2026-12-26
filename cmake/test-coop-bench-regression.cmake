# SPDX-License-Identifier: GPL-3.0-or-later
# B-084 / D-078 regression proof: the robust median gate must still catch a
# genuine co-op CPU regression. We inject a synthetic +20% per-tick cost into
# the co-op path (--inject-overhead-pct 20) and force a verdict
# (--no-inconclusive, so the noise-floor retry path cannot mask it); the median
# overhead then lands around +20% >> the 5% budget and the bench MUST exit
# nonzero. A pass (rc 0) here means the gate would wave a 20% regression
# through, which is exactly the bug this test guards against. More trials than
# the live gate so the forced median is stable under box noise.
execute_process(COMMAND "${BENCH}" 200 --trials 11 --inject-overhead-pct 20 --no-inconclusive
                RESULT_VARIABLE rc OUTPUT_VARIABLE report ERROR_VARIABLE errors)
if(NOT report MATCHES "cpu timed active P2: min_ticks=[1-9][0-9]*")
  message(FATAL_ERROR "CPU regression trials did not measure active P2: ${report}")
endif()
if(rc EQUAL 0)
  message(FATAL_ERROR "coop-bench did NOT catch an injected +20% co-op regression (rc=0)")
elseif(rc EQUAL 1 AND errors MATCHES "FAIL CPU overhead")
  message(STATUS "co-op perf regression caught (rc=1), as expected")
else()
  message(FATAL_ERROR "coop-bench regression test lacked CPU failure (rc=${rc}, expected 1): ${errors}")
endif()
