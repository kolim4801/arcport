#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Deterministic wrapper verdicts plus CLI and active-window boundary checks.
set -eu
bench=$1
src=$2
cmake=$3
ctest=$4
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
cat > "$tmp/bench" <<'MOCK'
#!/bin/sh
echo 'cpu timed active P2: min_ticks=8'
case "$COOP_TEST_RESULT" in
  cpu) echo 'coop-bench: FAIL CPU overhead 20% > 5%' >&2; exit 1 ;;
  ram) echo 'coop-bench: FAIL RAM delta 32 MB > 16 MB' >&2; exit 1 ;;
  skip) exit 77 ;;
  pass) exit 0 ;;
  *) exit 2 ;;
esac
MOCK
chmod +x "$tmp/bench"
export COOP_TEST_RESULT
for COOP_TEST_RESULT in ram pass error; do
  if "$cmake" -DBENCH="$tmp/bench" -P "$src/cmake/test-coop-bench-regression.cmake" > "$tmp/log" 2>&1; then
    cat "$tmp/log"; exit 1
  fi
done
COOP_TEST_RESULT=cpu
"$cmake" -DBENCH="$tmp/bench" -P "$src/cmake/test-coop-bench-regression.cmake"
# Use the actual configured test (including its skip property) with a fake bench.
"$cmake" -S "$src" -B "$tmp/config" > "$tmp/config.log" 2>&1
sed "s|$tmp/config/coop-bench|$tmp/bench|g" "$tmp/config/CTestTestfile.cmake" > "$tmp/CTestTestfile.cmake"
COOP_TEST_RESULT=skip
"$ctest" --test-dir "$tmp" -R '^coop_bench$' -V > "$tmp/log" 2>&1
if ! grep -q 'Skipped' "$tmp/log"; then cat "$tmp/log"; exit 1; fi
for value in '' nope 12junk -1 257 999999999999999999999999999999; do
  rc=0
  "$bench" --inject-ram-mb "$value" > "$tmp/log" 2>&1 || rc=$?
  if [ "$rc" -ne 2 ]; then cat "$tmp/log"; exit 1; fi
done
rc=0
"$bench" --inject-ram-mb > "$tmp/log" 2>&1 || rc=$?
[ "$rc" -eq 2 ]
# The final trial used to cross frame 210 when the minimum batch size applied.
# A one-trial budget larger than the entire active window must also be bounded.
for spec in '1 26 8' '181 1 180'; do
  # Intentional splitting of the three literal numeric test parameters.
  # shellcheck disable=SC2086
  set -- $spec
  "$bench" "$1" --trials "$2" --retries 0 --budget-cpu 10000 --budget-ram 10000 --no-inconclusive > "$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
  if ! grep -q "per_trial=$3" "$tmp/log" ||
     ! grep -q "cpu timed frames: end_max=210 " "$tmp/log"; then cat "$tmp/log"; exit 1; fi
done
# Both numeric boundaries are accepted; avoid a timing assertion here.
for value in 0 256; do
  "$bench" 8 --trials 1 --budget-cpu 10000 --budget-ram 10000 --no-inconclusive --inject-ram-mb "$value" > "$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
done
