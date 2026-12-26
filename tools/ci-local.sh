#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Local CI (authoritative gate when GitHub Actions is unavailable, D-020).
# Runs: clean check, a -Werror build+tests, an ASan/UBSan build+tests, and an
# aarch64 cross-configure smoke check when the cross toolchain is installed.
set -eu
cd "$(dirname "$0")/.."

# Suppress a known SDL+libdbus LeakSanitizer false positive (SDL caches its
# D-Bus connection for the process lifetime; see tests/lsan.supp). Only affects
# the ASan build; scoped to third-party libdbus frames, never our code.
LSAN_OPTIONS="suppressions=$PWD/tests/lsan.supp${LSAN_OPTIONS:+:$LSAN_OPTIONS}"
export LSAN_OPTIONS

sh tools/check-clean.sh

echo "== shellcheck (if available) =="
if command -v shellcheck >/dev/null 2>&1; then
  shellcheck tools/check-clean.sh tools/ci-local.sh tools/size-gate.sh tests/size-gate-test.sh \
    tools/perf-proxy.sh tools/cross-determinism.sh tests/game-gate-skip-contract.sh \
    tools/install/arcport-install.sh tests/installer/test-installer.sh tests/installer-output-contract.sh \
    packaging/linux/install packaging/linux/setup-gui \
    tools/make-release.sh tools/make-run.sh \
    tools/vim1s-deploy.sh tools/vim1s-collect.sh tools/vim1s-cross-build.sh \
    tools/oracle/oracle-capture.sh tools/oracle/oracle-synth.sh \
    tools/oracle/oracle-metrics.sh tests/oracle/test-oracle.sh
else
  echo "skip: shellcheck not installed"
fi

echo "== build: CI preset (-Werror) =="
cmake --preset ci
cmake --build --preset ci
ctest --preset ci

echo "== ARC-17 release gate: headless --game app integration (audit #14) =="
# Feature-complete is measured on APP behaviour, not only library tests: the
# real arcport binary replays --game/--start-state scenarios (char-gen ->
# first map -> dialogue -> save/load -> world map) over the synthetic install
# via --input-script with deterministic stats assertions. Runs even when the
# full ctest suite is filtered. ARC-35: release verification is fail-closed —
# on a no-SDL build the gate reports CTest "Skipped" (SKIP_RETURN_CODE) in
# the plain suite, but this dedicated release run exports
# ARCPORT_GAME_GATE_STRICT=1 and FAILS instead of silently skipping app-gate
# coverage (a skipped release test never counts as passed).
ARCPORT_GAME_GATE_STRICT=1 ctest --test-dir build-ci -R '^game_gate$' --output-on-failure

echo "== ARC-36 installer output gate: LEGAL §6b path-leak (audit #15 rest) =="
# Runtime leg of the LEGAL §6b installer contract: even when the plain suite
# is filtered, this dedicated run pins that error AND success messages of
# packaging/linux/install leak no user paths (placeholders only).
ctest --test-dir build-ci -R '^installer_output_contract$' --output-on-failure

echo "== binary-size + dep gate (B-047, x86_64) =="
sh tools/size-gate.sh build-ci/arcport

echo "== float-gate (B-120): no float in sim state (D-025/D-026) =="
# Static gate over src/: any float/double type, float header or floating
# literal outside the D-042 measurement allowlist fails ci-local.
build-ci/float-gate src --allowlist tools/float-gate.allow --exclude platform

echo "== perf proxy (B-042): capped headless run + budget gate =="
# Limited arm64/resource-capped proxy (2 GB RAM, 4 vCPU where permitted). Skips
# cleanly when no VM/cgroup/ulimit cap can be applied — never fails ci-local for
# missing privileges (D-036; real VIM1S is the authority, B-048).
sh tools/perf-proxy.sh build-ci/arcport build-ci/perf-check

echo "== build: sanitizer (ASan+UBSan) =="
cmake --preset ci-asan
cmake --build --preset ci-asan
ctest --preset ci-asan

echo "== cross: aarch64-linux-gnu =="
if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
  cmake --preset arm64
  cmake --build --preset arm64
  echo "== binary-size + dep gate (B-047, aarch64) =="
  sh tools/size-gate.sh build-arm64/arcport aarch64-linux-gnu-
  echo "== cross-arch determinism gate (B-041 arm64 leg, B-118) =="
  # Skips cleanly (exit 0) when qemu-aarch64 is unavailable; the Lima arm64 VM
  # (B-022) and the real VIM1S board (B-104) stay the hardware authorities.
  sh tools/cross-determinism.sh build-ci/arcport build-arm64/arcport
  echo "== cross-arch determinism gate, realmap replay (B-119) =="
  # B-105 --input-script replay over the tests/synthetic_install.h fixture:
  # runtime-free [stats] lines (B-114 contract) + internal PNGs byte-identical
  # between the arches; skips like the trace leg when pieces are missing.
  sh tools/cross-determinism.sh build-ci/arcport build-arm64/arcport \
    --mode realmap --synth build-ci/synth_dump
else
  echo "skip: aarch64-linux-gnu-gcc not installed (arm64 build runs in Lima VM)"
fi

echo "ci-local: OK"
