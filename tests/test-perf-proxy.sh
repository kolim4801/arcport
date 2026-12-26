#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Synthetic cap/workload failures; no VM or cgroup privileges required.
set -eu
ROOT=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
mkdir "$TMP/bin"
cat > "$TMP/bin/systemd-run" <<'EOF'
#!/bin/sh
# Match systemd's rejection so an invalid scope command cannot pass this mock.
for arg do
  if [ "$arg" = --wait ]; then exit 64; fi
done
if [ "${CGROUP_RUN:-0}" = 1 ]; then
  while [ "$1" != sh ]; do shift; done
  exec "$@"
fi
exit 1
EOF
cat > "$TMP/bin/workload" <<'EOF'
#!/bin/sh
if [ "${WORK_RC:-0}" -ne 0 ]; then exit "$WORK_RC"; fi
if [ "${NO_CSV:-0}" = 1 ]; then exit 0; fi
while [ "$#" -gt 0 ]; do
  if [ "$1" = --stats-csv ]; then shift; touch "$1"; fi
  shift
done
EOF
cat > "$TMP/bin/gate" <<'EOF'
#!/bin/sh
exit "${GATE_RC:-0}"
EOF
cat > "$TMP/bin/limactl" <<'EOF'
#!/bin/sh
shift 2
exec "$@"
EOF
cat > "$TMP/bin/uname" <<'EOF'
#!/bin/sh
echo "${VM_ARCH:-aarch64}"
EOF
cat > "$TMP/bin/getconf" <<'EOF'
#!/bin/sh
echo "${VM_CPUS:-4}"
EOF
cat > "$TMP/bin/awk" <<'EOF'
#!/bin/sh
printf 'MemTotal: %s kB\n' "${VM_RAM:-2097152}" | /usr/bin/awk "$1"
EOF
chmod +x "$TMP/bin/"*
PATH="$TMP/bin:$PATH"
export PATH
check() {
  expected=$1
  shift
  rc=0
  env "$@" sh "$ROOT/tools/perf-proxy.sh" "$TMP/bin/workload" "$TMP/bin/gate" > "$TMP/log" 2>&1 || rc=$?
  if [ "$rc" -ne "$expected" ]; then cat "$TMP/log"; exit 1; fi
}
# The ulimit -v fallback is Linux-only (macOS sh rejects it): there the
# script must skip cleanly (exit 0) instead of running the workload.
if ( ulimit -v 2097152 ) 2>/dev/null; then HAVE_ULIMIT=1; else HAVE_ULIMIT=0; fi
ucheck() {
  if [ "$HAVE_ULIMIT" = 1 ]; then check "$@"; return; fi
  shift
  check 0 "$@"
  grep -q 'SKIP' "$TMP/log"
}
ucheck 0
ucheck 23 WORK_RC=23
ucheck 139 WORK_RC=139
ucheck 2 NO_CSV=1
check 23 CGROUP_RUN=1 WORK_RC=23
check 0 CGROUP_RUN=1
grep -q 'capped via systemd-run' "$TMP/log"
ucheck 1 GATE_RC=1
check 0 ARCPORT_ARM64_VM=test
grep -q 'verified arm64 VM' "$TMP/log"
check 23 ARCPORT_ARM64_VM=test WORK_RC=23
for setting in VM_ARCH=x86_64 VM_CPUS=8 VM_RAM=4194304; do
  check 0 ARCPORT_ARM64_VM=test "$setting" WORK_RC=23
  grep -q 'SKIP' "$TMP/log"
done
echo "perf proxy regressions OK"
