#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# ARC-35 (audit #14 rest): pin BOTH outcomes of the game_gate no-SDL skip.
#   1. real test_game_gate + stubbed no-SDL arcport -> exit GAME_GATE_SKIP_RC
#      (42) with the "scenario_groups_not_executed" counter (skip != pass)
#   2. same stub + ARCPORT_GAME_GATE_STRICT=1 -> exit 1, hard failure
#   3. the configured ctest must declare SKIP_RETURN_CODE: the skip maps to a
#      CTest "Skipped" verdict (never "Passed"), and the strict run FAILS
#   4. the release gate (tools/ci-local.sh) runs game_gate strict (fail-closed)
set -eu
gate=$1
src=$2
cmake=$3
ctest=$4
# Scratch (incl. the throwaway CMake configure) must honor TMPDIR and never
# fall back to a /tmp tmpfs — default to the project-wide scratch disk.
scratch=${TMPDIR:-${TMPDIR:-/tmp}}
mkdir -p "$scratch" || scratch=.
tmp=$(mktemp -d "$scratch/game-gate-skip.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# Stub arcport mimicking a PROBED no-SDL build: rejects --window (the SDL
# probe), while --game silently falls back to the plain realmap replay
# (exit 0, [stats] but no [game] lines). Synthetic output only (LEGAL §4).
mkdir -p "$tmp/bin"
cat > "$tmp/bin/arcport" <<'STUB'
#!/bin/sh
for arg in "$@"; do
  [ "$arg" = "--window" ] && exit 1
done
echo '[stats] frames=1 ticks=16'
STUB
chmod +x "$tmp/bin/arcport"

# 1. plain skip branch: dedicated exit code + honest skip counter. The empty
#    ARCPORT_GAME_GATE_STRICT prefix also PINS that empty means OFF — a stray
#    exported strict value in the outer environment must not flip this run.
rc=0
ARCPORT_GAME_GATE_STRICT='' ARCPORT_BIN="$tmp/bin/arcport" "$gate" > "$tmp/log" 2>&1 || rc=$?
[ "$rc" -eq 42 ] || { cat "$tmp/log"; exit 1; }
grep -q 'scenario_groups_not_executed=10' "$tmp/log" || { cat "$tmp/log"; exit 1; }
grep -q 'skip != pass' "$tmp/log" || { cat "$tmp/log"; exit 1; }

# 2. strict branch: the very same situation fails the release gate
rc=0
ARCPORT_GAME_GATE_STRICT=1 ARCPORT_BIN="$tmp/bin/arcport" "$gate" > "$tmp/log" 2>&1 || rc=$?
[ "$rc" -eq 1 ] || { cat "$tmp/log"; exit 1; }
grep -q 'FAIL: no-SDL build under ARCPORT_GAME_GATE_STRICT' "$tmp/log" || { cat "$tmp/log"; exit 1; }

# 3. CTest verdict wiring: configure the REAL project, swap the configured
# game_gate/arcport paths for the built gate + stub, and run the configured
# test through ctest — SKIP_RETURN_CODE must surface as Skipped, and the
# strict rerun must FAIL (a skipped app gate never counts as "Passed").
"$cmake" -S "$src" -B "$tmp/config" > "$tmp/config.log" 2>&1
sed -e "s|$tmp/config/test_game_gate|$gate|g" \
    -e "s|ARCPORT_BIN=$tmp/config/arcport|ARCPORT_BIN=$tmp/bin/arcport|g" \
    "$tmp/config/CTestTestfile.cmake" > "$tmp/CTestTestfile.cmake"
rc=0
ARCPORT_GAME_GATE_STRICT='' "$ctest" --test-dir "$tmp" -R '^game_gate$' -V > "$tmp/ct.log" 2>&1 || rc=$?
[ "$rc" -eq 0 ] || { cat "$tmp/ct.log"; exit 1; }
grep -q 'Skipped' "$tmp/ct.log" || { cat "$tmp/ct.log"; exit 1; }
if grep -q 'Passed' "$tmp/ct.log"; then cat "$tmp/ct.log"; exit 1; fi
rc=0
ARCPORT_GAME_GATE_STRICT=1 "$ctest" --test-dir "$tmp" -R '^game_gate$' > "$tmp/ct.log" 2>&1 || rc=$?
[ "$rc" -ne 0 ] || { cat "$tmp/ct.log"; exit 1; }
grep -q 'Failed' "$tmp/ct.log" || { cat "$tmp/ct.log"; exit 1; }

# 4. release verification is fail-closed: ci-local must run the gate strict
grep -q 'ARCPORT_GAME_GATE_STRICT=1' "$src/tools/ci-local.sh" || exit 1
