# SPDX-License-Identifier: GPL-3.0-or-later
# A retained co-op cache must be charged to co-op, even though CPU trials also
# populate it in the parent. Forking RAM children after CPU would mask it.
execute_process(COMMAND "${BENCH}" 40 --trials 1 --retries 0
                --inject-ram-mb 32 --budget-cpu 10000 --no-inconclusive
                RESULT_VARIABLE rc OUTPUT_VARIABLE report ERROR_VARIABLE errors)
if(NOT rc EQUAL 1 OR NOT errors MATCHES "FAIL RAM delta")
  message(FATAL_ERROR "Retained co-op RAM regression escaped (rc=${rc}): ${report} ${errors}")
endif()
