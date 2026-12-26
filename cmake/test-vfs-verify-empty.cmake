# SPDX-License-Identifier: GPL-3.0-or-later
# Regression: `arcport-vfs verify` must FAIL (nonzero) on an existing directory
# with no archive or loose layers, so a mistyped install path cannot pass
# verification (CodeRabbit PR #6 finding).

set(empty "${CMAKE_CURRENT_BINARY_DIR}/vfs_verify_empty_dir")
file(REMOVE_RECURSE "${empty}")
file(MAKE_DIRECTORY "${empty}")

execute_process(COMMAND "${ARCVFS}" verify "${empty}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc)
  message(FATAL_ERROR "verify of a layer-less dir should fail (rc=${rc})\n${out}${err}")
endif()
if(NOT err MATCHES "no archive or loose layers")
  message(FATAL_ERROR "expected a clear 'no layers' message on stderr, got:\n${err}")
endif()
message(STATUS "vfs verify empty-dir regression OK (rc=${rc})")
