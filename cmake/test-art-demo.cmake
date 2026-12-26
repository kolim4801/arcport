# SPDX-License-Identifier: GPL-3.0-or-later
# B-058: run the decoded-ART cache demo headlessly (SDL dummy driver) with a
# tight budget and confirm --stats reports live cache activity with evicts
# bounded under budget pressure. No game data (synthetic ART).
execute_process(
  COMMAND "${ARCPORT}" --frames 160 --art-demo --art-budget 1 --stats
  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "arcport --art-demo failed (${rc}):\n${out}${err}")
endif()
# The report prints: [stats] art_cache=... hits=N misses=N evicts=N
if(NOT out MATCHES "art_cache=")
  message(FATAL_ERROR "no art_cache line in --stats output:\n${out}")
endif()
if(NOT out MATCHES "misses=[1-9]")
  message(FATAL_ERROR "art cache recorded no misses (not exercised):\n${out}")
endif()
if(NOT out MATCHES "evicts=[1-9]")
  message(FATAL_ERROR "tight budget forced no evicts:\n${out}")
endif()
if(NOT out MATCHES "cache_tags art=\\([0-9.]+ MB, hits=[0-9]+ misses=[1-9][0-9]* evicts=[1-9][0-9]*\\) sector=\\(")
  message(FATAL_ERROR "no per-tag cache_tags line in --stats output:\n${out}")
endif()
message(STATUS "art-demo cache stats OK")
