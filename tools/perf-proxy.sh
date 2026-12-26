#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# B-042 limited arm64 / resource-capped perf proxy for ci-local (R11, D-036).
#
# Runs a short headless scripted scene under a VIM1S-class cap (2 GB RAM,
# 4 vCPU) and gates the emitted --stats-csv against docs/plan/perf-budget.limits
# via tools/perf-check. The cap is applied with the best mechanism available:
#
#   1. an arm64 VM (ARCPORT_ARM64_VM=<limactl instance>, if limactl is present);
#   2. a cgroup via systemd-run (MemoryMax=2G + CPUQuota=400% => cpu.max);
#   3. a plain `ulimit -v` 2 GB address-space fallback (cpu.max NOT applied).
#
# The proxy OVER-reports headroom (a fast host, no A35 throttle): a pass here is
# necessary, not sufficient — the real Khadas VIM1S is the authority (B-048),
# with the Cortex-A35 throttle factor from SPIKE B-045.
#
# It SKIPS CLEANLY (exit 0) with a clear message when no cap can be applied
# (no VM, no cgroup delegation / systemd, ulimit rejected) — it must never fail
# ci-local for missing privileges. A genuine budget breach under an applied cap
# DOES fail (exit 1); a usage/IO error is exit 2.
#
# Usage: perf-proxy.sh [ARCPORT_BIN] [PERFCHECK_BIN]   (defaults: build-ci/*)
set -eu

cd "$(dirname "$0")/.."

ARCPORT="${1:-build-ci/arcport}"
PERFCHECK="${2:-build-ci/perf-check}"
BUDGET="docs/plan/perf-budget.limits"
FRAMES="${ARCPORT_PERF_FRAMES:-120}"
MEM_BYTES=2147483648          # 2 GiB
CPU_QUOTA="400%"              # 4 vCPU (systemd => cpu.max "400000 100000")
ULIMIT_KB=2097152            # 2 GiB virtual address space

skip() { echo "perf-proxy: SKIP — $1"; echo "perf-proxy: (R11 authority is the real VIM1S, B-048/B-045)"; exit 0; }

[ -x "$ARCPORT" ]   || skip "no arcport binary at '$ARCPORT' (build the ci preset first)"
[ -x "$PERFCHECK" ] || skip "no perf-check binary at '$PERFCHECK'"
[ -f "$BUDGET" ]    || skip "no budget file at '$BUDGET'"

# Scratch lives OUTSIDE the repo so nothing is ever committed (LEGAL §6).
TMP="$(mktemp -d "${TMPDIR:-/tmp}/arcport-perf.XXXXXX")" || skip "mktemp failed"
trap 'rm -rf "$TMP"' EXIT
CSV="$TMP/perf.csv"

# Gate the CSV the capped run produced. $1 = how the cap was applied (for logs).
gate() {
  if [ ! -f "$CSV" ]; then
    echo "perf-proxy: ERROR capped run produced no --stats-csv" >&2
    exit 2
  fi
  echo "perf-proxy: capped via $1 — budget gate:"
  "$PERFCHECK" --stats "$CSV" --budget "$BUDGET"
}

# 1) arm64 VM (Lima/QEMU). Opt-in via env so CI without a VM never blocks here.
if [ -n "${ARCPORT_ARM64_VM:-}" ]; then
  if command -v limactl >/dev/null 2>&1; then
    # Verify guest hardware before claiming a capped arm64 run. MemTotal is
    # usable guest RAM (KiB); CPU count is the online virtual CPU count.
    # Guest shell expands the probe variables.
    # shellcheck disable=SC2016
    if ! limactl shell "$ARCPORT_ARM64_VM" sh -c '
      test "$(uname -m)" = aarch64 || exit 1
      awk "/^MemTotal:/ { found=1; if (\$2 <= 0 || \$2 > 2097152) exit 1 }
           END { if (!found) exit 1 }" /proc/meminfo || exit 1
      n=$(getconf _NPROCESSORS_ONLN) || exit 1
      test "$n" -ge 1 && test "$n" -le 4
    '; then
      skip "VM unavailable or not verified as arm64 with <=2 GiB RAM and <=4 CPUs"
    fi
    echo "perf-proxy: running in verified capped arm64 VM '$ARCPORT_ARM64_VM'"
    limactl shell "$ARCPORT_ARM64_VM" env SDL_VIDEODRIVER=dummy \
      "$ARCPORT" --frames "$FRAMES" --stats-csv "$CSV"
    gate "verified arm64 VM"
    exit $?
  fi
  skip "ARCPORT_ARM64_VM set but limactl not installed"
fi

# 2) cgroup via systemd-run (sets MemoryMax + CPUQuota => memory.max + cpu.max).
if command -v systemd-run >/dev/null 2>&1; then
  for scope in "--user --scope" "--scope"; do
    # shellcheck disable=SC2086,SC2016
    if systemd-run $scope -q \
         -p "MemoryMax=$MEM_BYTES" -p "CPUQuota=$CPU_QUOTA" \
         sh -c 'touch "$1"; shift; exec env SDL_VIDEODRIVER=dummy "$@"' sh \
         "$TMP/started" "$ARCPORT" --frames "$FRAMES" --stats-csv "$CSV" >/dev/null 2>&1; then
      gate "systemd-run ($scope, MemoryMax=2G CPUQuota=$CPU_QUOTA)"
      exit $?
    else
      rc=$?
      if [ -f "$TMP/started" ]; then exit "$rc"; fi
    fi
  done
  echo "perf-proxy: systemd-run unavailable (no system/user bus); trying ulimit"
fi

# 3) ulimit -v address-space fallback (RAM-ish cap only; cpu.max not applied).
# Probe cap setup separately; workload failures under a cap must fail CI.
# ulimit -v is a Linux/bash+dash extension (not POSIX); CI runs on Linux sh.
# shellcheck disable=SC3045
if ( ulimit -v "$ULIMIT_KB" 2>/dev/null ) ; then
  # shellcheck disable=SC3045
  if ( ulimit -v "$ULIMIT_KB" 2>/dev/null
       SDL_VIDEODRIVER=dummy exec "$ARCPORT" --frames "$FRAMES" \
         --stats-csv "$CSV" >/dev/null 2>&1 ) ; then
    echo "perf-proxy: NOTE only a 2 GB address-space cap was applied " \
         "(no cgroup/VM => 4 vCPU cpu.max NOT enforced)"
    gate "ulimit -v 2G (address space only)"
    exit $?
  else
    rc=$?
    echo "perf-proxy: ERROR workload failed under ulimit (rc=$rc)" >&2
    exit "$rc"
  fi
fi

skip "no arm64 VM, no cgroup (systemd-run) delegation, and ulimit -v rejected"
